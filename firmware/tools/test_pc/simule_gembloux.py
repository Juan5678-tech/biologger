"""Génère 7 rapports quotidiens FICTIFS d'un tag porté par une personne à Gembloux.
Aucune valeur n'est mesurée : tout est tiré d'hypothèses écrites ci-dessous (graine fixe)."""
import random, datetime as dt
random.seed(20261215)
TAG = 0x3C8E15                      # ID fictif
HOME = (50.56492, 4.69517)          # point fictif près du campus (lieu de nuit)
OTHERS = [0x5B07D4, 0xA1E9C3]       # deux autres tags fictifs (camarades)
# VeDBA moyenne/jour (g) : hypothèse ~1 à 3 h de marche (~0,25 g) et le reste au repos (~0,01 g)
VEDBA = {0:0.031,1:0.034,2:0.029,3:0.036,4:0.033,5:0.052,6:0.021}   # lundi=0
v = 4.12                            # tension initiale (V), baisse ~4 mV/jour + bruit ADC
last_fix = None
rows = []
for k in range(7):
    day = dt.date(2026,12,8) + dt.timedelta(days=k)          # jour couvert par le rapport
    midnight = int(dt.datetime(day.year,day.month,day.day,tzinfo=dt.timezone.utc).timestamp()) + 86400
    gps_start = midnight + 1805                               # premier réveil après 00:30 UTC
    if k == 4:                                                # nuit 5 : pas de fix en intérieur (60 s)
        utc = gps_start + 60 + 2
    else:
        ttff = random.randint(22, 48)
        lat = HOME[0] + random.gauss(0, 8e-5); lon = HOME[1] + random.gauss(0, 1.2e-4)  # ~10 m
        last_fix = (lat, lon, gps_start + ttff)
        utc = gps_start + ttff + 2
    v -= 0.004 + random.uniform(-0.003, 0.003)
    contacts = []
    for o in OTHERS:
        if day.weekday() < 5 and random.random() < 0.9:      # en cours la semaine
            slots = random.randint(4, 8)
            contacts.append((o, random.randint(-88, -61), slots * random.randint(6, 9)))
    if day.weekday() == 5: contacts.append((OTHERS[0], -79, 16))  # balade du samedi
    lat, lon, t = last_fix
    vedba = VEDBA[day.weekday()] + random.uniform(-0.002, 0.002)
    fields = [f"{TAG:06X}", str(utc), "1", f"{lat:.7f}", f"{lon:.7f}", str(t),
              f"{vedba:.5f}", f"{v:.4f}", str(len(contacts))]
    for o, r, h in contacts: fields += [f"{o:06X}", str(r), str(h)]
    rows.append(",".join(fields))
print("\n".join(rows))
