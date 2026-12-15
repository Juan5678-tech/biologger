#!/usr/bin/env python3
"""Outils PC du firmware de test « marche » (BoarTag / WildFi REV7).

Trois commandes :

  recuperer  lit le journal du tag par le port série (ex. COM3) et l'enregistre
             tel quel (dump_AAAAMMJJ_HHMMSS.txt), puis lance « convertir ».
  convertir  transforme ce fichier en CSV :
               *_movebank.csv  une ligne par position GPS (format type Movebank)
               *_complet.csv   une ligne par seconde (GPS + accéléro + pile + drapeaux)
               *_acc_brut.csv  chaque échantillon brut du BMI270 (12,5 Hz)
  carte      dessine la carte du trajet sur fond satellite (Esri World Imagery).

Exemples (Windows, dans firmware_test_marche) :
  python tools/marche.py recuperer --port COM3
  python tools/marche.py convertir donnees_marche/dump_20261216_101500.txt
  python tools/marche.py carte donnees_marche/marche_s1_movebank.csv

Dépendances : pip install pyserial matplotlib numpy pillow
"""
import argparse
import csv
import datetime as dt
import io
import math
import os
import statistics
import sys
import time
import urllib.request

# Drapeaux d'un enregistrement (voir main/record.h).
F_FIX, F_UTC, F_GGA, F_RAW_CUT, F_FIFO_OVF, F_IMU_ERR, F_GPS_SILENT = (1 << i for i in range(7))
FLAG_NAMES = [(F_FIX, "fix"), (F_UTC, "heure"), (F_GGA, "gga"), (F_RAW_CUT, "brut_tronque"),
              (F_FIFO_OVF, "fifo_pleine"), (F_IMU_ERR, "imu_erreur"), (F_GPS_SILENT, "gps_muet")]
NONE_U16, NONE_U8, NONE_I16 = 0xFFFF, 0xFF, -32768
ACC_LSB_PER_G = 8192.0          # BMI270 à ±4 g
ACC_PERIOD_S = 1 / 12.5         # 12,5 Hz


# --------------------------------------------------------------------------- outils
def iso(ms):
    """Epoch en ms -> 'AAAA-MM-JJ HH:MM:SS.mmm' (UTC), format accepté par Movebank."""
    t = dt.datetime.fromtimestamp(ms / 1000, tz=dt.timezone.utc)
    return t.strftime("%Y-%m-%d %H:%M:%S.") + f"{t.microsecond // 1000:03d}"


def haversine_m(lat1, lon1, lat2, lon2):
    r = 6_371_008.8
    p1, p2 = math.radians(lat1), math.radians(lat2)
    dp, dl = p2 - p1, math.radians(lon2 - lon1)
    a = math.sin(dp / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    return 2 * r * math.asin(math.sqrt(a))


def fr(x, d=1):
    return f"{x:.{d}f}".replace(".", ",")


# --------------------------------------------------------------------------- recuperer
def cmd_recuperer(a):
    try:
        import serial
    except ImportError:
        sys.exit("pyserial manque : pip install pyserial")
    os.makedirs(a.dossier, exist_ok=True)
    out = os.path.join(a.dossier, dt.datetime.now().strftime("dump_%Y%m%d_%H%M%S.txt"))

    ser = serial.Serial()
    ser.port, ser.baudrate, ser.timeout = a.port, a.baud, 0.2
    # Ne pas toucher DTR/RTS : sur beaucoup d'adaptateurs, cela redémarre l'ESP32.
    ser.dtr = False
    ser.rts = False
    ser.open()
    print(f"Port {a.port} ouvert. Recherche du menu (si rien ne se passe, appuyer sur RESET du tag)...")
    t_end = time.time() + 40
    buf = b""
    while time.time() < t_end:
        ser.write(b"menu\r\n")
        buf += ser.read(4096)
        if b"MENU>" in buf:
            break
    else:
        ser.close()
        sys.exit("Pas de réponse du tag. Vérifier le port, le câblage TX/RX/GND et le firmware flashé.")
    time.sleep(0.3)
    ser.reset_input_buffer()
    ser.write(b"d\r\n")
    print("Export en cours (≈ 1 min par heure de marche à 115200 bauds)...")
    lines, n_rec, last_print = [], 0, time.time()
    t_end = time.time() + a.delai
    pending = b""
    while time.time() < t_end:
        pending += ser.read(8192)
        *done, pending = pending.split(b"\n")
        for raw in done:
            line = raw.decode("ascii", "replace").rstrip("\r")
            lines.append(line)
            if line.startswith("R,"):
                n_rec += 1
        if time.time() - last_print > 2:
            print(f"  {n_rec} enregistrements reçus", end="\r")
            last_print = time.time()
        if any(l.startswith("#FIN") for l in lines[-3:]):
            break
    ser.close()
    with open(out, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    print(f"\n{n_rec} enregistrements -> {out}")
    if not any(l.startswith("#FIN") for l in lines):
        print("ATTENTION : marqueur #FIN absent, export probablement incomplet (augmenter --delai).")
    cmd_convertir(argparse.Namespace(dump=out, dossier=a.dossier, individu=a.individu,
                                     tag=a.tag, hdop_max=None, prefixe="marche"))


# --------------------------------------------------------------------------- convertir
def lire_dump(path):
    cols, rows, illisibles, fin = None, [], 0, None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if line.startswith("#COLONNES,"):
                cols = line.split(",")[1:]
            elif line.startswith("R,") and cols:
                vals = line.split(",")[1:]
                if len(vals) != len(cols):
                    illisibles += 1
                    continue
                rows.append(dict(zip(cols, vals)))
            elif line.startswith("#ILLISIBLE"):
                illisibles += 1
            elif line.startswith("#FIN,"):
                fin = int(line.split(",")[1])
    if cols is None:
        sys.exit(f"{path} : en-tête #COLONNES introuvable (ce n'est pas un export du firmware de test).")
    if fin is not None and fin != len(rows):
        print(f"ATTENTION : le tag annonçait {fin} enregistrements, {len(rows)} lus.")
    return rows, illisibles


def decoder(r):
    """Ligne brute -> valeurs physiques (None si absent)."""
    i = lambda k: int(r[k])
    f = lambda k: float(r[k]) if r[k] not in ("", "nan") else None
    flags = i("flags")
    d = {
        "session": i("session"), "seq": i("seq"), "uptime_ms": i("uptime_ms"), "flags": flags,
        "utc_ms": i("utc_ms") or None, "gps_utc_ms": i("gps_utc_ms") or None,
        "fix": bool(flags & F_FIX),
        "lat": i("lat_e7") / 1e7 if flags & F_FIX else None,
        "lon": i("lon_e7") / 1e7 if flags & F_FIX else None,
        "speed": None if i("speed_cms") == NONE_U16 else i("speed_cms") / 100,
        "heading": None if i("course_cdeg") == NONE_U16 else i("course_cdeg") / 100,
        "hdop": None if i("hdop_x100") == NONE_U16 else i("hdop_x100") / 100,
        "sats": None if i("sats") == NONE_U8 else i("sats"),
        "alt": None if i("alt_dm") == NONE_I16 else i("alt_dm") / 10,
        "batt_mv": i("batt_mv") or None,
        "ax": f("acc_x_g"), "ay": f("acc_y_g"), "az": f("acc_z_g"), "vedba": f("vedba_g"),
        "n_acc": i("n_acc"), "n_vedba": i("n_vedba"), "n_raw": i("n_raw"),
        "raw": [tuple(int(v) for v in s.split(";")) for s in r["raw_lsb"].split("|") if s],
        "drapeaux": "+".join(n for b, n in FLAG_NAMES if flags & b),
    }
    return d


def cmd_convertir(a):
    rows, illisibles = lire_dump(a.dump)
    recs = [decoder(r) for r in rows]
    if not recs:
        sys.exit("Aucun enregistrement valide dans l'export.")
    os.makedirs(a.dossier, exist_ok=True)
    sessions = sorted({r["session"] for r in recs})
    print(f"{len(recs)} enregistrements, {illisibles} illisibles, sessions : {sessions}")
    v = lambda x, d=6: "" if x is None else (f"{x:.{d}f}" if isinstance(x, float) else str(x))

    for s in sessions:
        rs = sorted((r for r in recs if r["session"] == s), key=lambda r: r["seq"])
        base = os.path.join(a.dossier, f"{a.prefixe}_s{s}")

        # 1) Tout, une ligne par enregistrement.
        with open(base + "_complet.csv", "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["session", "seq", "uptime-s", "timestamp-tag", "timestamp-gps", "fix",
                        "location-lat", "location-long", "ground-speed-m-s", "heading-deg",
                        "gps-satellite-count", "gps-hdop", "height-above-msl-m", "battery-V",
                        "acc-mean-x-g", "acc-mean-y-g", "acc-mean-z-g", "vedba-g",
                        "n-acc", "n-vedba", "drapeaux"])
            for r in rs:
                w.writerow([s, r["seq"], v(r["uptime_ms"] / 1000, 3),
                            iso(r["utc_ms"]) if r["utc_ms"] else "",
                            iso(r["gps_utc_ms"]) if r["gps_utc_ms"] else "", int(r["fix"]),
                            v(r["lat"], 7), v(r["lon"], 7), v(r["speed"], 2), v(r["heading"], 2),
                            v(r["sats"]), v(r["hdop"], 2), v(r["alt"], 1),
                            v(r["batt_mv"] / 1000 if r["batt_mv"] else None, 3),
                            v(r["ax"], 5), v(r["ay"], 5), v(r["az"], 5), v(r["vedba"], 5),
                            r["n_acc"], r["n_vedba"], r["drapeaux"]])

        # 2) Positions GPS (type Movebank) : fix valide, une ligne par seconde GPS.
        seen, fixes, rejet_hdop = set(), [], 0
        for r in rs:
            if not r["fix"] or not r["gps_utc_ms"] or r["gps_utc_ms"] in seen:
                continue
            if a.hdop_max is not None and (r["hdop"] is None or r["hdop"] > a.hdop_max):
                rejet_hdop += 1
                continue
            seen.add(r["gps_utc_ms"])
            fixes.append(r)
        with open(base + "_movebank.csv", "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["event-id", "timestamp", "location-long", "location-lat",
                        "individual-local-identifier", "tag-local-identifier", "sensor-type",
                        "gps:satellite-count", "gps:hdop", "ground-speed", "heading",
                        "height-above-msl", "tag-voltage", "vedba-g", "acc-mean-x-g",
                        "acc-mean-y-g", "acc-mean-z-g"])
            for k, r in enumerate(fixes, 1):
                w.writerow([k, iso(r["gps_utc_ms"]), v(r["lon"], 7), v(r["lat"], 7), a.individu, a.tag,
                            "gps", v(r["sats"]), v(r["hdop"], 2), v(r["speed"], 2), v(r["heading"], 2),
                            v(r["alt"], 1), v(r["batt_mv"]), v(r["vedba"], 5),
                            v(r["ax"], 5), v(r["ay"], 5), v(r["az"], 5)])

        # 3) Accéléromètre brut. Heure approximative : échantillons espacés de 80 ms,
        #    le dernier daté à la fermeture de l'enregistrement (incertitude ~0,2 s).
        with open(base + "_acc_brut.csv", "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["session", "seq", "i", "timestamp-approx", "uptime-s-approx",
                        "x-lsb", "y-lsb", "z-lsb", "x-g", "y-g", "z-g"])
            for r in rs:
                n = len(r["raw"])
                for j, (x, y, z) in enumerate(r["raw"]):
                    back = (n - 1 - j) * ACC_PERIOD_S * 1000
                    w.writerow([s, r["seq"], j, iso(r["utc_ms"] - back) if r["utc_ms"] else "",
                                f"{(r['uptime_ms'] - back) / 1000:.3f}", x, y, z,
                                f"{x / ACC_LSB_PER_G:.5f}", f"{y / ACC_LSB_PER_G:.5f}",
                                f"{z / ACC_LSB_PER_G:.5f}"])

        # Résumé de la session.
        dur = (rs[-1]["uptime_ms"] - rs[0]["uptime_ms"]) / 1000
        dist = sum(haversine_m(p["lat"], p["lon"], q["lat"], q["lon"]) for p, q in zip(fixes, fixes[1:]))
        hd = [r["hdop"] for r in fixes if r["hdop"] is not None]
        ve = [r["vedba"] for r in rs if r["vedba"] is not None]
        print(f"\nSession {s} : {len(rs)} enregistrements, durée {dur / 60:.1f} min")
        print(f"  positions GPS gardées : {len(fixes)} ({100 * len(fixes) / len(rs):.0f} % des secondes)"
              + (f", {rejet_hdop} rejetées (HDOP > {a.hdop_max})" if rejet_hdop else ""))
        if fixes:
            print(f"  distance cumulée (brute, bruit GPS compris) : {dist:.0f} m")
        if hd:
            print(f"  HDOP médian : {statistics.median(hd):.2f}")
        if ve:
            print(f"  VeDBA moyen : {statistics.fmean(ve):.3f} g")
        pb = sum(1 for r in rs if r["flags"] & (F_FIFO_OVF | F_IMU_ERR))
        if pb:
            print(f"  ATTENTION : {pb} secondes avec FIFO pleine ou erreur IMU")
        print(f"  -> {base}_movebank.csv, _complet.csv, _acc_brut.csv")


# --------------------------------------------------------------------------- carte
ESRI = "https://server.arcgisonline.com/ArcGIS/rest/services/World_Imagery/MapServer/tile/{z}/{y}/{x}"
ESRI_CREDIT = "Fond : Esri World Imagery (Source: Esri, Vantor, Earthstar Geographics, and the GIS User Community)"


def ll2world(lat, lon, z):
    """Web Mercator -> pixels « monde » au zoom z (tuiles de 256 px)."""
    import numpy as np
    n = 2 ** z * 256
    x = (np.asarray(lon) + 180) / 360 * n
    r = np.radians(np.asarray(lat))
    y = (1 - np.log(np.tan(r) + 1 / np.cos(r)) / math.pi) / 2 * n
    return x, y


def mosaique(xmin, xmax, ymin, ymax, z, cache):
    """Assemble les tuiles Esri couvrant la zone. Renvoie (image, x0px, y0px) ou None."""
    from PIL import Image
    tx0, tx1, ty0, ty1 = int(xmin // 256), int(xmax // 256), int(ymin // 256), int(ymax // 256)
    if (tx1 - tx0 + 1) * (ty1 - ty0 + 1) > 400:
        print("Zone trop grande pour le fond satellite.")
        return None
    os.makedirs(cache, exist_ok=True)
    img = Image.new("RGB", ((tx1 - tx0 + 1) * 256, (ty1 - ty0 + 1) * 256), (40, 40, 40))
    for tx in range(tx0, tx1 + 1):
        for ty in range(ty0, ty1 + 1):
            p = os.path.join(cache, f"esri_{z}_{tx}_{ty}.jpg")
            if not os.path.exists(p):
                req = urllib.request.Request(ESRI.format(z=z, x=tx, y=ty),
                                             headers={"User-Agent": "boartag-test-marche/1.0"})
                try:
                    with urllib.request.urlopen(req, timeout=15) as resp:
                        data = resp.read()
                except Exception as e:  # pas d'Internet, proxy...
                    print(f"Fond satellite indisponible ({e}). Carte sans fond.")
                    return None
                with open(p, "wb") as f:
                    f.write(data)
            img.paste(Image.open(p).convert("RGB"), ((tx - tx0) * 256, (ty - ty0) * 256))
    return img, tx0 * 256, ty0 * 256


def cmd_carte(a):
    import numpy as np
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    import matplotlib.patheffects as pe
    from matplotlib.collections import LineCollection

    with open(a.csv, encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    rows = [r for r in rows if r.get("location-lat") and r.get("location-long")]
    if len(rows) < 2:
        sys.exit("Moins de 2 positions GPS : pas de carte possible.")
    lat = np.array([float(r["location-lat"]) for r in rows])
    lon = np.array([float(r["location-long"]) for r in rows])
    t = np.array([dt.datetime.strptime(r["timestamp"], "%Y-%m-%d %H:%M:%S.%f")
                  .replace(tzinfo=dt.timezone.utc).timestamp() for r in rows])
    ved = np.array([float(r["vedba-g"]) if r.get("vedba-g") else np.nan for r in rows])

    # Zoom : le plus fort (<= 18) où le trajet tient dans ~1500 px de large.
    z = 18
    while z > 10:
        x, y = ll2world(lat, lon, z)
        if max(x.max() - x.min(), (y.max() - y.min()) * 16 / 9) < 1500:
            break
        z -= 1
    x, y = ll2world(lat, lon, z)
    cy, hh = (y.min() + y.max()) / 2, max((y.max() - y.min()) * 0.62, 150)
    hw = max(hh * 16 / 9, (x.max() - x.min()) * 0.62 / 0.75)
    hh = hw * 9 / 16
    cx = (x.min() + x.max()) / 2 - hw * 0.2          # panneau d'info à gauche
    x_lo, x_hi, y_lo, y_hi = cx - hw, cx + hw, cy - hh, cy + hh

    fig = plt.figure(figsize=(19.2, 10.8), dpi=a.dpi)
    ax = fig.add_axes([0, 0, 1, 1])
    fond = mosaique(x_lo, x_hi, y_lo, y_hi, z, a.cache) if a.fond == "esri" else None
    if fond:
        img, ox, oy = fond
        ax.imshow(img, extent=(ox, ox + img.width, oy + img.height, oy), interpolation="lanczos")
        ax.imshow(np.zeros((2, 2, 4)) + [0, 0, 0, 0.12], extent=(x_lo, x_hi, y_hi, y_lo), zorder=1)
    else:
        ax.set_facecolor("#24302e")
    ax.set_xlim(x_lo, x_hi)
    ax.set_ylim(y_hi, y_lo)
    ax.axis("off")

    elapsed = (t - t[0]) / 60
    if a.couleur == "vedba" and np.isfinite(ved).any():
        val, cmap, lab = np.nan_to_num(ved, nan=np.nanmin(ved)), plt.get_cmap("viridis"), "VeDBA (g)"
    else:
        val, cmap, lab = elapsed, plt.get_cmap("plasma"), "Temps depuis le départ (min)"
    norm = plt.Normalize(np.nanmin(val), max(np.nanmax(val), np.nanmin(val) + 1e-6))
    pts = np.column_stack([x, y])
    segs = np.stack([pts[:-1], pts[1:]], axis=1)
    # Pas de trait à travers une coupure GPS de plus de 30 s.
    keep = np.diff(t) <= 30
    segs, sval = segs[keep], ((val[:-1] + val[1:]) / 2)[keep]
    ax.add_collection(LineCollection(segs, colors="white", linewidths=5, alpha=0.8, zorder=3, capstyle="round"))
    lc = LineCollection(segs, cmap=cmap, norm=norm, linewidths=2.8, zorder=4, capstyle="round")
    lc.set_array(sval)
    ax.add_collection(lc)
    step = max(1, len(x) // 400)                 # points : au plus ~400 marqueurs
    sc = ax.scatter(x[::step], y[::step], c=val[::step], cmap=cmap, norm=norm, s=14,
                    edgecolors="white", linewidths=0.4, zorder=5)
    halo = [pe.withStroke(linewidth=3.5, foreground="black")]
    ax.scatter([x[0]], [y[0]], s=170, color="#2ecc71", edgecolor="black", zorder=7)
    ax.scatter([x[-1]], [y[-1]], s=170, marker="s", color="#e74c3c", edgecolor="black", zorder=7)
    ax.annotate("Départ", (x[0], y[0]), xytext=(14, 14), textcoords="offset points", color="white",
                fontsize=14, fontweight="bold", path_effects=halo, zorder=8)
    ax.annotate("Arrivée", (x[-1], y[-1]), xytext=(14, -18), textcoords="offset points", color="white",
                fontsize=14, fontweight="bold", path_effects=halo, zorder=8)

    # Panneau d'information.
    dist = sum(haversine_m(lat[i], lon[i], lat[i + 1], lon[i + 1]) for i in range(len(lat) - 1))
    dur = t[-1] - t[0]
    dts = np.diff(t)
    debut = dt.datetime.fromtimestamp(t[0], tz=dt.timezone.utc)
    fig.patches.append(plt.Rectangle((0.018, 0.47), 0.31, 0.49, transform=fig.transFigure,
                                     facecolor="#0d1b1b", alpha=0.8, edgecolor="none", zorder=9))
    fig.text(0.032, 0.915, a.titre, color="white", fontsize=24, fontweight="bold", zorder=10)
    info = (f"{debut:%d/%m/%Y}, départ {debut:%H:%M} UTC\n"
            f"Positions GPS : {len(lat)}   ·   distance ≈ {fr(dist / 1000, 2)} km\n"
            f"Durée ≈ {dur / 60:.0f} min   ·   vitesse moy. ≈ {fr(dist / dur * 3.6 if dur else 0, 1)} km/h\n"
            f"Intervalle GPS médian : {fr(float(np.median(dts)), 1)} s\n"
            f"Tag WildFi REV7 (L70 + BMI270), firmware de test\n"
            f"{a.mention}")
    fig.text(0.032, 0.86, info, color="white", fontsize=14.5, va="top", linespacing=1.65, zorder=10)
    cax = fig.add_axes([0.032, 0.53, 0.27, 0.022], zorder=11)
    cb = fig.colorbar(sc, cax=cax, orientation="horizontal")
    cb.set_label(lab, color="white", fontsize=13)
    cb.ax.tick_params(colors="white", labelsize=12)
    cb.outline.set_edgecolor("white")

    # Échelle et nord.
    mpp = 156543.03392 * math.cos(math.radians(float(lat.mean()))) / 2 ** z
    bar_m = next(b for b in (2000, 1000, 500, 200, 100, 50, 20) if b / mpp < (x_hi - x_lo) * 0.2)
    bar_px = bar_m / mpp
    xs, ys = x_lo + (x_hi - x_lo) * 0.035, y_lo + (y_hi - y_lo) * 0.93
    ax.plot([xs, xs + bar_px], [ys, ys], color="black", lw=9, solid_capstyle="butt", zorder=9)
    ax.plot([xs, xs + bar_px / 2], [ys, ys], color="white", lw=6, solid_capstyle="butt", zorder=10)
    ax.plot([xs + bar_px / 2, xs + bar_px], [ys, ys], color="#222", lw=6, solid_capstyle="butt", zorder=10)
    for xx, tx in [(xs, "0"), (xs + bar_px, f"{bar_m} m")]:
        ax.text(xx, ys - (y_hi - y_lo) * 0.025, tx, color="white", fontsize=13, ha="center",
                path_effects=halo, zorder=10)
    fig.text(0.955, 0.925, "N", color="white", fontsize=24, fontweight="bold", ha="center", path_effects=halo)
    axn = fig.add_axes([0.94, 0.82, 0.03, 0.09])
    axn.axis("off"); axn.set_xlim(-1, 1); axn.set_ylim(-1, 1)
    axn.fill([0, -0.7, 0, 0], [1, -1, -0.5, 1], color="white", ec="black", lw=1.2)
    axn.fill([0, 0.7, 0, 0], [1, -1, -0.5, 1], color="#333", ec="black", lw=1.2)
    credit = (ESRI_CREDIT + "  ·  " if fond else "") + "Trajet : mesures GPS du tag (non corrigées)"
    fig.text(0.995, 0.008, credit, color="white", fontsize=10.5, ha="right", va="bottom",
             path_effects=[pe.withStroke(linewidth=2.5, foreground="black")])

    out = a.sortie or os.path.splitext(a.csv)[0].replace("_movebank", "") + "_carte.png"
    fig.savefig(out, dpi=a.dpi)
    print(f"Carte : {out} (zoom {z}, {len(lat)} points, {dist:.0f} m)")


# --------------------------------------------------------------------------- main
def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    r = sub.add_parser("recuperer", help="lire le journal du tag par le port série")
    r.add_argument("--port", default="COM3")
    r.add_argument("--baud", type=int, default=115200)
    r.add_argument("--dossier", default="donnees_marche")
    r.add_argument("--delai", type=int, default=1800, help="durée max de l'export (s)")
    r.add_argument("--individu", default="marcheur-test")
    r.add_argument("--tag", default="WildFi-REV7")

    c = sub.add_parser("convertir", help="export brut -> CSV (Movebank, complet, accéléro brut)")
    c.add_argument("dump")
    c.add_argument("--dossier", default="donnees_marche")
    c.add_argument("--prefixe", default="marche")
    c.add_argument("--individu", default="marcheur-test")
    c.add_argument("--tag", default="WildFi-REV7")
    c.add_argument("--hdop-max", type=float, default=None, help="rejeter les positions au HDOP plus grand")

    m = sub.add_parser("carte", help="carte du trajet à partir d'un *_movebank.csv")
    m.add_argument("csv")
    m.add_argument("--sortie")
    m.add_argument("--titre", default="Marche réelle – campus de Gembloux")
    m.add_argument("--fond", choices=["esri", "aucun"], default="esri")
    m.add_argument("--couleur", choices=["temps", "vedba"], default="temps")
    m.add_argument("--cache", default="tuiles_cache")
    m.add_argument("--dpi", type=int, default=200)
    m.add_argument("--mention", default="Données mesurées (non simulées)",
                   help="dernière ligne du panneau (à changer si ce ne sont pas des mesures réelles)")

    a = p.parse_args()
    {"recuperer": cmd_recuperer, "convertir": cmd_convertir, "carte": cmd_carte}[a.cmd](a)


if __name__ == "__main__":
    main()
