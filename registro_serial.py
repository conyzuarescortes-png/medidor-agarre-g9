"""
Registro y analisis de pruebas - Medidor de agarre G9.

El sistema funciona solo (el ESP32-C3 sirve la pagina web). Este script es OPCIONAL:
sirve para guardar las mediciones como evidencia de las pruebas.

Uso:
  1) Grabar desde la placa (detener con Ctrl+C):
       python registro_serial.py grabar COM3
       python registro_serial.py grabar COM3 --nombre prueba_masas_500g
  2) Analizar un registro ya guardado (grafica + tabla de repeticiones):
       python registro_serial.py analizar datos/prueba_masas_500g.csv

Requisitos: Python 3.9+, pip install pyserial matplotlib
"""
import argparse
import csv
import datetime as dt
import os
import sys

CABECERA = ["t_ms", "p_Pa", "dif_Pa", "max_Pa", "saturado", "reps"]


def grabar(puerto, nombre):
    import serial  # pyserial
    os.makedirs("datos", exist_ok=True)
    if not nombre:
        nombre = "registro_" + dt.datetime.now().strftime("%Y%m%d_%H%M%S")
    ruta = os.path.join("datos", nombre + ".csv")
    eventos = os.path.join("datos", nombre + "_eventos.txt")
    print(f"Conectando a {puerto} a 115200 baudios...")
    with serial.Serial(puerto, 115200, timeout=1) as s, \
         open(ruta, "w", newline="") as f, open(eventos, "w") as fe:
        w = csv.writer(f)
        w.writerow(CABECERA)
        n = 0
        print(f"Grabando en {ruta}. Presiona INICIO en la placa. Ctrl+C para terminar.")
        try:
            while True:
                linea = s.readline().decode(errors="ignore").strip()
                if not linea:
                    continue
                if linea.startswith("#") or linea.startswith("t_ms"):
                    print(linea)
                    fe.write(f"{dt.datetime.now().isoformat()} {linea}\n")
                    continue
                partes = linea.split(",")
                if len(partes) == len(CABECERA):
                    w.writerow(partes)
                    n += 1
                    if n % 10 == 0:
                        print(f"\r{n} muestras  |  presion relativa {int(partes[2]) / 1000:6.2f} kPa", end="")
        except KeyboardInterrupt:
            print(f"\nListo: {n} muestras en {ruta}")
    if n:
        analizar(ruta)


def detectar_repeticiones(t, dif, inicio=500, fin=250):
    """Misma regla que el firmware: empieza sobre 0,5 kPa y termina bajo 0,25 kPa."""
    reps, dentro, pico, t0 = [], False, 0, 0
    for ti, d in zip(t, dif):
        if not dentro and d > inicio:
            dentro, pico, t0 = True, d, ti
        if dentro:
            pico = max(pico, d)
            if d < fin:
                reps.append((t0, ti, pico))
                dentro = False
    return reps


def analizar(ruta):
    import matplotlib.pyplot as plt
    t, dif, sat = [], [], []
    with open(ruta) as f:
        for fila in csv.DictReader(f):
            t.append(int(fila["t_ms"]) / 1000)
            dif.append(int(fila["dif_Pa"]))
            sat.append(fila["saturado"] == "1")
    if not t:
        print("El archivo no tiene muestras.")
        return
    t0 = t[0]
    t = [x - t0 for x in t]
    reps = detectar_repeticiones(t, dif)
    dur = t[-1] - t[0]
    frec = (len(t) - 1) / dur if dur > 0 else 0
    print(f"\nMuestras: {len(t)}  |  duracion: {dur:.1f} s  |  frecuencia: {frec:.1f} Hz")
    print(f"Muestras saturadas: {sum(sat)}")
    if reps:
        picos = [p / 1000 for _, _, p in reps]
        media = sum(picos) / len(picos)
        de = (sum((p - media) ** 2 for p in picos) / (len(picos) - 1)) ** 0.5 if len(picos) > 1 else 0
        print("\nRepeticion | maximo (kPa)")
        for i, p in enumerate(picos, 1):
            print(f"{i:>10} | {p:.2f}")
        print(f"Promedio {media:.2f} kPa | desv. estandar {de:.2f} kPa | CV {100 * de / media if media else 0:.1f} %")

    fig, ax = plt.subplots(figsize=(10, 4.5))
    ax.plot(t, [d / 1000 for d in dif], lw=1.4, label="Presion relativa")
    for i, (a, b, p) in enumerate(reps, 1):
        ax.annotate(f"{p / 1000:.2f}", (a, p / 1000), textcoords="offset points", xytext=(0, 6), ha="left", fontsize=8)
    ax.set_xlabel("Tiempo (s)")
    ax.set_ylabel("Presion relativa (kPa)")
    ax.set_title(os.path.basename(ruta) + f"  ({frec:.1f} Hz, {len(reps)} repeticiones)")
    ax.grid(alpha=0.3)
    ax.legend(loc="upper right")
    salida = os.path.splitext(ruta)[0] + ".png"
    fig.tight_layout()
    fig.savefig(salida, dpi=150)
    print(f"Grafica guardada en {salida}")
    if "--sin-ventana" not in sys.argv:
        plt.show()


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description="Registro y analisis del medidor de agarre G9")
    sub = ap.add_subparsers(dest="modo", required=True)
    g = sub.add_parser("grabar")
    g.add_argument("puerto", help="Puerto de la placa, p. ej. COM3 o /dev/ttyUSB0")
    g.add_argument("--nombre", default="", help="Nombre del archivo, sin extension")
    a = sub.add_parser("analizar")
    a.add_argument("archivo")
    a.add_argument("--sin-ventana", action="store_true")
    args = ap.parse_args()
    if args.modo == "grabar":
        grabar(args.puerto, args.nombre)
    else:
        analizar(args.archivo)
