# Cómo funciona mini-NPU, paso a paso (guía para entender RISC-V)

Esta guía recorre el proyecto en el mismo orden en que ocurren las cosas: compilar el
firmware, arrancar el core RISC-V, hablar con el hardware, ejecutar un job y verificarlo.
Cada paso tiene un comando para que lo veas tú mismo.

```
  tests/run_tests.py  ──► jobs.bin ──► sim/sim_main.cpp (host) ──DPI──► soc_top.sv
         ▲                                                            │
         └──────────── results.bin ◄──────────────────────────────────┘
                                    PicoRV32 (firmware) ──► npu_tile (MAC)
```

## 0. RISC-V en 5 minutos

- **32 registros** de 32 bits: `x0` a `x31`. `x0` siempre vale 0. Tienen nombres de ABI:
  `sp` (stack pointer), `ra` (dirección de retorno), `a0..a7` (argumentos y valor de retorno),
  `t0..t6` (temporales), `s0..s11` (guardados).
- **Load/store:** solo `lw`/`sw` (y sus variantes de byte y media palabra) tocan memoria.
  Las demás instrucciones operan entre registros. `sw a0, 0(t0)` = "guarda a0 en la
  dirección que hay en t0".
- **Todo es memoria:** no hay instrucciones especiales para dispositivos. Escribir en
  `0x10000000` imprime un carácter porque el hardware *decodifica* esa dirección como UART.
  Esto se llama **MMIO** (memory-mapped I/O).
- Este core usa **RV32IM**: enteros de 32 bits (I) más multiplicación/división (M).

## 1. Compilar: de C a instrucciones

```bash
make build/firmware.bin
llvm-objdump -d --no-show-raw-insn build/firmware.elf | less
```

- `clang --target=riscv32 -march=rv32im` compila `start.S` y `main.c` para RISC-V.
- `sw/fw/link.ld` dice **dónde** va cada cosa: el código empieza en `0x0` porque ahí
  arranca el core después del reset.
- `llvm-objcopy -O binary` saca los bytes puros (`firmware.bin`, ~1.9 KB). Eso es lo que el
  host carga en la RAM.

## 2. Arranque: las primeras instrucciones

Así se ve `start.S` ya compilado (direcciones reales):

```
0x00  lui   sp, 0x8          # sp = 0x8000: la pila crece hacia abajo desde aquí
0x04  auipc t0, 0x0          # t0 = inicio de .bss
0x0c  auipc t1, 0x0          # t1 = fin de .bss
0x14  bgeu  t0, t1, 0x24     # ¿terminé?
0x18  sw    zero, 0(t0)      # escribe 0 (bss debe empezar en cero)
0x1c  addi  t0, t0, 4
0x20  j     0x14             # repite
0x28  jalr  main             # llama a main()
0x2c  lui   t0, 0x10000
0x30  addi  t0, t0, 4        # t0 = 0x10000004 = SIM_EXIT
0x34  sw    a0, 0(t0)        # el valor de retorno de main termina la simulación
```

Lo que tienes que notar: no hay sistema operativo. El core simplemente empieza a leer
instrucciones en la dirección 0, y este código prepara lo mínimo para que C funcione.

## 3. Hablar con el hardware (MMIO)

El primer `puts_uart("[fw] ...")` de `main()` el compilador lo convirtió en esto:

```
0xc0  lui  a2, 0x10000       # a2 = 0x10000000 = UART_TX
0xc4  li   t4, 0x5b          # '['
0xc8  sw   t4, 0(a2)         # escribe el carácter en la UART
0xcc  li   s0, 0x66          # 'f'
0xd0  sw   s0, 0(a2)
0xd4  li   s1, 0x77          # 'w'
...
```

Cada `sw` sale del core como una **transacción de bus** (en `rtl/soc_top.sv`):

| Señal de PicoRV32 | Valor en `sw t4, 0(a2)` |
| --- | --- |
| `mem_valid` | 1 (hay una petición) |
| `mem_addr` | `0x10000000` |
| `mem_wdata` | `0x0000005b` |
| `mem_wstrb` | `1111` (escritura de 4 bytes) |

`soc_top` compara la dirección (`is_uart`), hace `$write("%c")`, y responde con
`mem_ready = 1` en el siguiente ciclo. Si la dirección no existe, levanta `bus_error`.

**Para verlo:** compila con `make clean && make TRACE=1`, corre
`python3 tests/run_tests.py --random 1 --trace` y busca en GTKWave `mem_valid`, `mem_addr`
y `mem_wdata` alrededor de los primeros ciclos.

## 4. Un job: el firmware controla el tile

`run_job()` hace exactamente lo que hace el controlador de una NPU real:

1. **Valida** el descriptor (dimensiones en cero → `ERR_DIMS`; no cabe en la SRAM → `ERR_TOO_BIG`).
2. **Mueve datos:** copia A y B de la RAM a la SRAM del tile (`0x20010000`).
3. **Programa registros:** escribe M, N, K y los offsets (`0x20000008...`).
4. **Arranca:** `TILE_CTRL = 1`.
5. **Espera** a que termine. En ensamblador es este ciclo de 3 instrucciones:

```
0x34c  lw   a3, 4(s3)        # lee TILE_STATUS (s3 = 0x20000000)
0x350  andi a3, a3, 2        # aísla el bit DONE
0x354  beqz a3, 0x34c        # si no terminó, vuelve a leer
```

6. **Copia C de regreso** a la RAM y reporta en la cola de completions.

Dentro de `rtl/npu_tile.sv`, el tile hace una multiplicación-acumulación por ciclo:
`acc += A[i][k] * B[k][j]`, y al terminar cada `k` guarda `C[i][j]`. Por eso un job de
16x16x16 tarda 4096 ciclos de tile (16×16×16 MACs).

## 5. Las colas: cómo se hablan el host y el firmware

Están en RAM, definidas una sola vez en `sw/include/npu_map.h`:

- **Submission queue (SQ, `0x8000`):** el host escribe el descriptor y **después** sube
  `tail`. El firmware compara `head != tail` para saber si hay trabajo.
- **Completion queue (CQ, `0x8800`):** el firmware escribe el resultado y **después** sube
  su `tail`. El host lo lee y sube `head`.

La regla de oro: **primero los datos, luego el índice**. Si se invierte, el otro lado puede
leer un descriptor a medio escribir. Es la causa de muchos bugs reales difíciles de reproducir.

## 6. El host y el "transactor"

`sim/sim_main.cpp` no usa el bus del core. Escribe y lee la RAM directamente con dos
funciones **DPI-C** exportadas desde `soc_top.sv` (`ram_write`, `ram_read`). Es el mismo
concepto que un transactor de emulador o una carga por backdoor: el software del host
manipula el chip sin pasar por sus pines. El host:

1. Pone el chip en reset y carga `firmware.bin` en la RAM.
2. Suelta el reset: PicoRV32 empieza en la dirección 0 (paso 2).
3. Cada N ciclos envía un job por la SQ y revisa la CQ.
4. Al final escribe `results.bin`.

## 7. El checker

`tests/run_tests.py` genera los jobs (casos límite + aleatorios), calcula la respuesta
esperada con NumPy (multiplicación con desbordamiento de int32) y compara elemento por
elemento. También comprueba que los jobs inválidos devuelvan el error correcto.

Prueba que el checker sirve: rompe algo a propósito en `npu_tile.sv`, recompila y confirma
que la regresión falla.

## 7b. Spike: el modelo de referencia de la ISA

**Spike** (`riscv-isa-sim`) es el simulador oficial de RISC-V. No tiene ciclos, buses ni
caches: ejecuta instrucción por instrucción exactamente como dice la especificación. En
la industria se usa como *modelo de referencia*: si tu core (RTL) y Spike no coinciden,
alguno de los dos está mal, y casi siempre es el RTL.

Aquí lo usamos para una tercera opinión sobre cada job:

| Quién calcula C | Cómo |
| --- | --- |
| NumPy | `golden()` en `run_tests.py` (int64 y luego recorte a int32) |
| Tile (RTL en Verilator) | El firmware programa el MAC y copia C de regreso |
| Spike | `sw/ref/matmul_ref.c`: los mismos 3 `for` de siempre, en instrucciones RISC-V |

Cómo funciona `make spike` (o `python3 tests/run_tests.py --spike`):

1. `run_tests.py` genera `build/jobs_data.c`: cada matriz A y B como arreglo de C
   (`static const uint32_t a3[] = {0x...};`) y una tabla `JOBS[]` con M, N, K y punteros.
2. Compila `sw/ref/*.c` + `jobs_data.c` con clang para `rv32im_zicsr`, con el linker script
   `sw/ref/link_spike.ld` (RAM en `0x80000000`, que es donde Spike espera el programa).
3. Corre `spike --isa=rv32im_zicsr_zicntr -m0x80000000:0x100000 build/matmul_ref.elf`.
4. El programa imprime `job N checksum 0x... instret M` por cada job.
5. El checksum es FNV-1a sobre las palabras de C. Python calcula el mismo checksum sobre
   el resultado de NumPy y sobre el del tile: los tres deben ser iguales.

**¿Cómo imprime algo un programa en Spike si no hay UART?** Con **HTIF** (Host-Target
Interface), dos variables especiales `tohost` / `fromhost` en la sección `.tohost`:

- `tohost = (código << 1) | 1` termina la simulación con ese código de salida.
- `tohost = &magic_mem` pide al host una *syscall*; `magic_mem = {64 (write), 1 (stdout),
  &buffer, longitud}`. Spike la ejecuta y responde escribiendo `fromhost`.

Es el mismo patrón que el SQ/CQ del NPU: memoria compartida + una variable que avisa.

**El número `spk_instr`** dice cuántas instrucciones costó la multiplicación en software.
16x16x16 son 4096 MACs: el tile las hace en 4096 ciclos, el software necesita ~37 000
instrucciones (cargas, multiplicación, suma, índices, saltos), y en PicoRV32 con CPI de 4 a 6
serían más de 150 000 ciclos. Por eso existen los aceleradores.

Para ver cada instrucción que Spike ejecuta:

```bash
spike -l --isa=rv32im_zicsr_zicntr -m0x80000000:0x100000 build/matmul_ref.elf 2>&1 | head -40
spike -d --isa=rv32im_zicsr_zicntr -m0x80000000:0x100000 build/matmul_ref.elf   # depurador interactivo
```

En el depurador: `until pc 0 0x80000000` para llegar al inicio, `reg 0 a0` para ver un
registro, Enter para avanzar una instrucción, `q` para salir.

En el repo [riscv-verilator-tests](https://github.com/hackko/riscv-verilator-tests) se va un
paso más allá: se compara la traza del core RTL contra la de Spike **instrucción por
instrucción**.

## 8. Cómo se conecta con un chip real

| mini-NPU | En un SoC de IA real |
| --- | --- |
| PicoRV32 + `main.c` | Core RISC-V de control + firmware |
| `npu_tile` | Tiles de cómputo / unidades tensoriales |
| Copia de datos por el CPU | Motores DMA (ejercicio 3) |
| SQ / CQ en RAM | Colas de comandos entre driver y firmware |
| `sim_main.cpp` + DPI | Driver del host + transactores del emulador |
| `run_tests.py` + NumPy | Framework de pruebas + modelo de referencia |
| Spike | Modelo de referencia de la ISA (co-simulación contra el RTL) |
| 9% de uso del tile | El "memory wall": mover datos cuesta más que calcular |

**Verificación vs emulación:** en una empresa de chips, DV (simulación) cubre casos
puntuales con mucha visibilidad, y emulación corre cargas largas y reales (Linux, kernels de
IA, estrés multicore). Cuando emulación encuentra un bug, DV lo reproduce en simulación y lo
convierte en un test dirigido de la regresión. El ejercicio 11 practica justo ese flujo.

## 9. Plan para tu primera sesión (2–3 horas)

0. `bash scripts/setup_ubuntu.sh` (una sola vez, ~10 min por Spike).
1. `make test` y lee la tabla de resultados. Luego `make spike` y compara `tile_cyc` con `spk_instr`.
2. Abre `build/sim.log` y relaciona cada línea `[fw]` con el código de `main.c`.
3. `llvm-objdump -d build/firmware.elf` y encuentra el ciclo de espera del tile (paso 4).
4. Compila con trazas y encuentra en GTKWave un `sw` a la UART (paso 3) y `tile.busy` de un job.
5. Rompe el tile, verifica que el checker falla, y restáuralo.
6. Empieza `docs/EXERCISES.md` por el ejercicio 1.
