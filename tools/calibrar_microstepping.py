#!/usr/bin/env python3
"""Mide el microstepping con pulsos STEP y un ángulo observado en el motor."""

import argparse
import json
import math
from pathlib import Path
import signal
import time


MOTORS = ("feeder", "filmdrive", "pickup")
PIN_KEYS = ("pinEnable", "pinDirection", "pinStep")
HEADER_LABELS = {"pinctrl-bcm2835", "pinctrl-bcm2711", "pinctrl-rp1"}
TMC2208_PINS = {2: ("VIO", "GND"), 4: ("GND", "VIO"),
                8: ("GND", "GND"), 16: ("VIO", "VIO")}
DIVISIONS = (1, 2, 4, 8, 16, 32, 64, 128, 256)


def positive_float(text):
    value = float(text)
    if not math.isfinite(value) or value <= 0:
        raise argparse.ArgumentTypeError("debe ser un número positivo y finito")
    return value


def pulse_count(text):
    value = int(text)
    if not 1 <= value <= 3200:
        raise argparse.ArgumentTypeError("debe estar entre 1 y 3200 pulsos")
    return value


def motor_config(path, motor):
    config = json.loads(path.read_text(encoding="utf-8"))
    pins = [config[name][key] for name in MOTORS for key in PIN_KEYS]
    if any(type(pin) is not int or pin < 0 for pin in pins):
        raise ValueError("los números GPIO de los motores deben ser enteros no negativos")
    if len(set(pins)) != len(pins):
        raise ValueError("hay GPIO compartidos entre señales de motores")
    selected = config[motor]
    if type(selected.get("invert", False)) is not bool:
        raise ValueError(f"el valor de invert para {motor} debe ser booleano")
    return selected, pins


def send_pulses(request, step, enable, pulses, frequency, low, high):
    half_period = 0.5 / frequency
    try:
        request.set_value(enable, low)
        time.sleep(0.05)
        for _ in range(pulses):
            request.set_value(step, high)
            time.sleep(half_period)
            request.set_value(step, low)
            time.sleep(half_period)
        time.sleep(0.05)
    finally:
        request.set_values({step: low, enable: high})


def move_motor(args):
    try:
        import gpiod
        from gpiod.line import Direction, Value
    except ImportError as error:
        raise RuntimeError("la prueba de movimiento requiere python3-libgpiod 2.x") from error

    config, motor_pins = motor_config(args.config, args.motor)
    enable, direction, step = (config[key] for key in PIN_KEYS)
    low, high = Value.INACTIVE, Value.ACTIVE
    direction_level = high if (args.sentido == "ccw") == config.get("invert", False) else low
    settings = {
        enable: gpiod.LineSettings(direction=Direction.OUTPUT, output_value=high),
        direction: gpiod.LineSettings(direction=Direction.OUTPUT, output_value=direction_level),
        step: gpiod.LineSettings(direction=Direction.OUTPUT, output_value=low),
    }
    for path in sorted(Path("/dev").glob("gpiochip*")):
        with gpiod.Chip(str(path)) as chip:
            if chip.get_info().label not in HEADER_LABELS:
                continue
            if any(chip.get_line_info(pin).used for pin in motor_pins):
                raise RuntimeError("los GPIO de motores están ocupados. Cierra ambas aplicaciones")
            with chip.request_lines(settings, consumer="gugusse-calibracion") as request:
                print(f"{args.motor}: {args.pulsos} pulsos STEP a {args.frecuencia} Hz.", flush=True)
                send_pulses(request, step, enable, args.pulsos, args.frecuencia, low, high)
            print("Prueba completada. Mide el ángulo total y usa el subcomando calcular.")
            return
    raise RuntimeError("no se encontró el controlador GPIO de la Raspberry Pi")


def calculate(args):
    motor_angle = args.angulo * args.relacion
    measured = args.pulsos * args.paso_motor / motor_angle
    division = min(DIVISIONS, key=lambda value: abs(math.log(measured / value)))
    expected = args.pulsos * args.paso_motor / division

    print(f"División calculada: {measured:.2f} micropasos por paso completo.")
    if abs(motor_angle - expected) > 0.08 * expected:
        print("La medida está alejada de las divisiones habituales. Repite la prueba antes de ajustar el perfil.")
        return

    print(f"Microstepping estimado: 1/{division}.")
    print(f"Pulsos STEP por vuelta del motor: {360 * division / args.paso_motor:.2f}.")
    print(f"Factor sobre un perfil de referencia a 1/{args.referencia}: ×{division / args.referencia:g}.")
    print("Aplica el factor a distancias en pasos y velocidades en pasos por segundo dentro de cada aplicación.")
    if division in TMC2208_PINS:
        ms1, ms2 = TMC2208_PINS[division]
        print(f"TMC2208 en STEP/DIR para 1/{division}: MS1={ms1}, MS2={ms2}.")


def interrupt(_signum, _frame):
    raise KeyboardInterrupt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)

    move = commands.add_parser("mover", help="enviar pulsos a un motor sin película ni carga")
    move.add_argument("--config", type=Path, required=True, help="hardwarecfg.json de Python o C++")
    move.add_argument("--motor", choices=MOTORS, required=True)
    move.add_argument("--pulsos", type=pulse_count, default=800)
    move.add_argument("--frecuencia", type=int, choices=range(20, 401), default=200, metavar="20-400")
    move.add_argument("--sentido", choices=("cw", "ccw"), default="cw")

    calc = commands.add_parser("calcular", help="estimar la división sin acceder a GPIO")
    calc.add_argument("--pulsos", type=pulse_count, default=800)
    calc.add_argument("--angulo", type=positive_float, required=True, help="grados totales observados")
    calc.add_argument("--paso-motor", type=positive_float, default=1.8, help="grados por paso completo")
    calc.add_argument("--relacion", type=positive_float, default=1.0, help="vueltas del motor por vuelta del eje observado")
    calc.add_argument("--referencia", type=int, choices=DIVISIONS, default=8, help="división del perfil actual")

    args = parser.parse_args()
    try:
        if args.command == "mover":
            signal.signal(signal.SIGTERM, interrupt)
            move_motor(args)
        else:
            calculate(args)
    except KeyboardInterrupt:
        parser.exit(130, "Prueba interrumpida. Descarta esa medición.\n")
    except (OSError, KeyError, TypeError, ValueError, RuntimeError) as error:
        parser.exit(1, f"No se pudo completar la prueba: {error}\n")


if __name__ == "__main__":
    main()
