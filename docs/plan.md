# A3DSR – terv

Tervdokumentum, 2026-12-06. Az A3DSR egy hordozható C99 szoftveres 3D hangmotor, az R3DSR testvére: ugyanaz a
szellem, csak képpontok helyett hangmintákat számol. Ez a jegyzet rögzíti, mit akarunk, mit nem, milyen sorrendben
épül fel, és hogyan ellenőrizzük.

Állapot: az **1. mérföldkő kész** (lásd a végén).

---

## Célok

- **Egy mag, két fájl:** `a3dsr.h` / `a3dsr.c`, csak a C szabványos könyvtárral (`math.h`, `string.h`). A betöltők
  (WAV, később más) külön fájlokban, csak azt linkeled, amit használsz.
- **Nincs allokáció a magban:** minden puffert (források, hangok állapota, kimenet) a hívó ad. A keverő így
  hívható a platform hangvisszahívásából (audio callback) is, ahol tilos a `malloc` és a zár.
- **Determinisztikus, bájtra azonos kimenet:** ugyanaz a bemenet és ugyanazok a paraméterváltások ugyanott
  ugyanazt a kimenetet adják – akkor is, ha a hívó másképp darabolja a keverést (egy 1000 frame-es hívás = sok
  apró hívás), és később akkor is, ha több szálon keverünk.
- **Ami ki van kapcsolva, az nem kerül semmibe:** a hangonkénti belső ciklus funkciónként külön változatban
  fordul (rámpa / állandó erősítés, később szűrő, újramintavételezés), mint az R3DSR span-változatai.
- **Kézzel kiszámolt tesztek:** minden elvárt érték levezethető papíron; a teszteket úgy ellenőrizzük, hogy
  elrontjuk az általuk őrzött kódot, és megnézzük, hogy elbuknak.
- **Mért teljesítmény a README-ben:** hány hang keverhető egy mag ~1%-ából 48 kHz-en.
- **Platformfüggetlen mag:** a hangkimenet (WASAPI, waveOut, SDL, ALSA, …) a magon kívül van, példaként.

## Nem célok

- Teljes HRTF-adatbázis (SOFA-fájlok, konvolúció mérhető impulzusválaszokkal). Egyszerű, olcsó irányjelzések
  igen (ITD/ILD, fejárnyék), valódi HRTF nem.
- Geometriai hangterjedés (sugárkövetés, portálok, diffrakció). Az elzárást (occlusion) a játék mondja meg egy
  számmal; a motor csak alkalmazza.
- Térhatású kimenet 5.1/7.1-re vagy ambisonics. Sztereó kimenet (fejhallgató és hangszóró).
- Tömörített formátumok a magban (Ogg, MP3). Később lehet külön betöltő, a mag csak PCM-et lát.
- Zene-szekvenszer, effektláncok, DAW-szerű busz-rendszer. Egy keverő, hangokkal.
- Hangkimeneti eszközök kezelése a magban.

---

## Belső formátumok

| Mit | Döntés | Miért |
|---|---|---|
| Keverés | 32 bites `float`, sztereó, váltott (interleaved) | egyszerű, gyors asztali CPU-n, nincs túlcsordulás a keverés közben; FPU-s MCU-n is megy |
| Forráspuffer | `int16_t` PCM, mono (1. mérföldkő); később sztereó és `float` | a betöltő ide konvertál mindent; feleannyi memória, mint a float |
| Mintavételi frekvencia | a hívó választja (`a3_init`), tipikusan 48000 vagy 44100 | a platform kimenete diktálja |
| Puffer frekvenciája | az 1. mérföldkőben meg kell egyeznie a keverőével; a 3.-tól újramintavételezve | a Doppler úgyis hozza a resamplert |
| Kimenet | `float` (nem vágott) vagy `int16_t` (vágott, kerekített) | WASAPI float-ot, waveOut és WAV int16-ot kér |
| int16 ↔ float | `s / 32768`, vissza `x * 32768`, kerekítés `floor(x + 0,5)`, vágás [-32768, 32767] | egy int16 minta 1,0-s erősítéssel bitre pontosan visszajön |
| Blokkméret | `A3_BLOCK_FRAMES` = 256 frame, a kontextusban levő akkumulátor | 2 KB, belefér az L1-be; a hívás hossza tetszőleges, belül darabolunk |
| Paraméter-rámpa | `ramp_frames`, alapból a frekvencia / 200 (5 ms) | az erősítés lineárisan csúszik az új értékre, így nincs „cipzárzaj” (zipper noise) |

**Determinizmus és lebegőpont:** a mag nem használ `/fp:fast`-ot és nem enged FMA-összevonást (GCC/Clang:
`-ffp-contract=off`, MSVC: az alap `/fp:precise`). A `sinf`/`cosf`/`powf` hangonként és blokkonként egyszer fut,
nem mintánként; ezek ugyanazon a platformon determinisztikusak.

**A rámpa nem függ a hívások darabolásától:** egy rámpa a kezdőértékből (`start`) és az eltelt frame-ek számából
(`k`) számol: `g = start + (cél - start) * k / ramp_frames`. Nem lépésenként adogatunk össze, így mindegy, hány
hívásra oszlik. Új rámpa csak akkor indul, ha a cél (bitre) megváltozott – az aktuális értékből.

**Az első blokk nem rámpázik:** egy most induló hang rögtön a célerősítéssel szól (nincs felúszás nulláról).
A hang eleje úgyis a hangfájl dolga.

---

## A nyilvános API vázlata (`a3dsr.h`)

A legfontosabb döntés: **a forrás az, amit a játék mond; a hang (voice) az, amire a keverő emlékszik.**

- `a3_source` – csak paraméterek, a játék írja: puffer, pozíció, erősítés, távolságmodell, ismétlés, és egy
  `play_count` számláló. 0 = áll; ha megváltozik, a hang elölről indul. A játék soha nem nyúl a keverő
  állapotához, ezért a forrástömb egy az egyben átadható egy másik szálnak (pillanatkép).
- `a3_voice` – a keverő állapota forrásonként: hol tart a pufferben, mekkora az aktuális erősítés, hol tart a
  rámpa. Csak a keverő írja.
- `a3_listener` – pozíció, előre- és felfelé mutató irány, fő erősítés.
- `a3_context` – frekvencia, rámpahossz, hallgató, a két tömb (forrás, hang) és a 256 frame-es akkumulátor.

```c
a3_context ctx;
static a3_source sources[32];
static a3_voice voices[32];

a3_init(&ctx, 48000, sources, voices, 32);
a3_source_init(&sources[0]);          /* erősítés 1, inverz távolság, ref 1 m, max 1000 m */
sources[0].buffer = &explosion;       /* a3_buffer: int16 minták, frame-szám, frekvencia */
sources[0].position = a3_vec3_make(3, 0, -2);
sources[0].play_count++;              /* indítás (újraindítás) */

ctx.listener.position = ...;          /* minden játék-frame-ben */
a3_mix_s16(&ctx, out, frames);        /* vagy a3_mix_float; out: frames * 2 minta, a hívóé */
```

Segédfüggvények, amelyeket a játék és a tesztek is használnak:
- `a3_distance_gain(source, distance)` – a távolságmodell önmagában.
- `a3_pan_gains(pan, &left, &right)` – az egyenletes teljesítményű (equal-power) pánozás.
- `a3_voice_finished(ctx, i)` – lejátszotta-e a nem ismétlődő forrás a pufferét.

Koordináták: jobbkezes, mint az R3DSR: +X jobbra, +Y fel, a hallgató alapból −Z felé néz. A „jobbra” irány
`forward × up`.

---

## A 3D funkciók és sorrendjük

### 1. Távolság szerinti csillapítás (1. mérföldkő)

Az OpenAL „clamped” modelljei, `d` a [ref, max] tartományba szorítva:
- `A3_DISTANCE_INVERSE` (alap): `ref / (ref + rolloff * (d - ref))`
- `A3_DISTANCE_LINEAR`: `1 - rolloff * (d - ref) / (max - ref)`, alul 0-ra vágva
- `A3_DISTANCE_EXPONENTIAL`: `(d / ref) ^ (-rolloff)`
- `A3_DISTANCE_NONE`: 1

### 2. Sztereó pánozás (1. mérföldkő), utána egyszerű irányjelzések (2. mérföldkő)

- 1\. mérföldkő: `pan = (forrás − hallgató)/|…| · jobbra` ∈ [−1, 1], θ = (pan + 1)·π/4, bal = cos θ,
  jobb = sin θ. Középen mindkettő √½ (−3 dB), így a teljesítmény állandó. Elöl és hátul ugyanúgy szól.
- 2\. mérföldkő: **ITD** (a két fül közti időkülönbség, max. ~0,66 ms, egész frame-ekre kerekítve vagy
  törtkésleltetéssel) és **ILD / fejárnyék**: a távolabbi fül jele egy egypólusú aluláteresztőn megy át, amelynek
  határfrekvenciája a szöggel csökken. Hátulról jövő hangra enyhe tompítás (az elöl/hátul megkülönböztetéséhez).
  Közeli forrásnál (a ref távolságon belül) a pánozás a közép felé szűkül, hogy a fejen átmenő forrás ne
  ugorjon.
- Mindkettő hangonként kapcsolható; kikapcsolva a változata nem fut.

### 3. Doppler újramintavételezéssel (3. mérföldkő)

- A hallgató és a forrás sebessége (a játék adja, vagy a pozíciók különbségéből), a hangsebesség és egy szorzó
  a kontextusban. A lejátszási sebesség `(c − v_hallgató) / (c − v_forrás)` a köztük levő irányra vetítve, felül és
  alul korlátozva.
- Ugyanez a lépés oldja meg a különböző frekvenciájú puffereket: a pozíció 32.32 fixpontos (egész frame +
  tört), a lépés is fixpontos, így bitre determinisztikus és nem csúszik el hosszú hangoknál.
- Interpoláció: lineáris (olcsó), később opcionálisan 4 pontos Hermite. Rámpázott lépésköz, hogy a
  hangmagasság se ugorjon.
- `pitch` paraméter a forrásban (Doppler nélkül is hasznos).

### 4. Elzárás és aluláteresztő szűrő (4. mérföldkő)

- `occlusion` ∈ [0, 1] a forrásban: erősítést csökkent és egy egypólusú (később kétpólusú) aluláteresztőt zár.
  A hangonkénti szűrőállapot a `a3_voice`-ban van. 0-nál a szűrő változata nem fut.
- Ugyanez a szűrő a légköri csillapításra (távolsággal tompuló magasak), egy kontextusszintű együtthatóval.

### 5. Egyszerű visszhang / korai visszaverődések (5. mérföldkő)

- Egy közös küldés-busz (send): minden hang egy `reverb_send` arányban küld bele, a busz egyszer fut blokkonként.
- Korai visszaverődések: néhány (4–8) késleltetett, szűrt, pánozott koppintás egy rögzített „szoba” méretéből.
- Késő utózengés: egyszerű Schroeder/Freeverb-jellegű hálózat (párhuzamos fésűszűrők + mindentáteresztők),
  fix méretekkel. A késleltetővonalak memóriáját a hívó adja (`a3_reverb_init(…, puffer, méret)`).
- Bájtra azonos marad: rögzített sorrend, float, nincs véletlen.

### 6. Hangkorlát és prioritások (6. mérföldkő)

- `max_voices`: blokkonként a hallható forrásokból a legfontosabbak szólnak. Fontosság =
  `priority` (a játék adja) × hallható erősítés (távolság, elzárás után).
- Holtversenyben a kisebb index nyer, hogy determinisztikus legyen.
- Ami kiesik, „virtuálisan” tovább halad (a pozíciója nő), így ha visszajön, nem az elejéről szól. Ki- és
  belépéskor rövid rámpa.
- A nem hallható (0 erősítésű) hangok kihagyása már előtte is olcsó.

### Később, ha kell

- Sztereó (nem térbeli) források zenéhez és UI-hangokhoz; `relative` forrás (a hallgatóhoz rögzítve).
- Streamelés: a hívó által adott körpuffer, amit egy másik szál tölt (dekóder), a keverő csak olvassa.
- Dithering az int16 kimenethez (determinisztikus, rögzített magú zajjal).
- Több szálon keverés (lásd lent).

---

## Szálkezelés

- A `a3_mix_*` a platform hangvisszahívásából fut: **nem allokál, nem zár, nem vár, nem ír fájlt**. Futási ideje
  a hangok számával lineáris, és előre becsülhető (a hangkorlát ezt fogja korlátozni).
- A játék szála csak `a3_source`-okat és a hallgatót írja. A keverő szála csak az `a3_voice`-okat írja.
- Az 1. mérföldkőben a hívó felel azért, hogy a kettő ne fusson egyszerre ugyanazon a forrástömbön (offline
  rendereléshez, tesztekhez ez elég). A **3–4. mérföldkő mellett** jön a hármas pufferelt pillanatkép: a játék
  egy teljes forrástömb + hallgató példányt tölt ki, egy atomi indexcserével adja át, a keverő a legfrissebbet
  veszi. A mag ehhez csak a tömbmutató cseréjét igényli (`ctx.sources`); az atomi művelet a platformpéldában
  van (C99-ben nincs `stdatomic`).
- Több szálon keverés (később): a hangokat szálanként szétosztjuk, **mindegyik hang a saját blokkpufferébe**
  keveredik, és egy szál adja össze őket **hang-index szerinti sorrendben** – így a lebegőpontos összeadás
  sorrendje ugyanaz, mint egy szálon, és a kimenet bájtra azonos. A blokkpuffereket a hívó adja.

## Platformkimenet a magon kívül

- `examples/` alatt WAV-ba renderelő példák (1. mérföldkő: `flyby`).
- `win32_demo/` (2. mérföldkő mellett): egy Win32 ablak, ahol egérrel mozgatható a forrás, **waveOut**
  kimenettel (C-ből a legegyszerűbb, COM nélkül, 4 × 10 ms-os pufferrel). Utána **WASAPI** shared módban
  (float, eseményvezérelt), mert annak kisebb a késleltetése. Mindkettő külön fájl, a mag nem tud róluk.
- A `docs/platforms.md` leírja, hogyan kell bekötni SDL-be, miniaudióba vagy egy MCU I2S DMA-jába.

## Betöltők

- **WAV** (1. mérföldkő, `a3dsr_wav.c`): memóriából olvas, bájtonként (endian- és igazításfüggetlen), soha nem
  olvas a pufferen kívül. PCM 8/16/24/32 bit, IEEE float 32, `WAVE_FORMAT_EXTENSIBLE`; 1 vagy 2 csatorna, kérésre
  monóra keverve. Mindent `int16`-ra alakít. Az `A3DSR_REALLOC` / `A3DSR_FREE` makrókon át allokál (a mag
  nem). A túl nagy `data` méretet a fájl végéhez vágja (sok WAV-író hibásan írja), páratlan chunkoknál kezeli a
  kitöltő bájtot. Hiba esetén szöveges üzenet.
- WAV fejléc írása is (`a3_wav_header`, 44 bájt a hívó pufferébe) – a tesztek és a példák ezzel írnak.
- Később: Ogg Vorbis (stb_vorbis-szal), QOA (egyszerű, gyors, MCU-barát).

## Tesztstratégia

- `tests/` alatt egy program = egy teszt, `ctest` futtatja; a közös `test_util.h` a `CHECK` makróval, mint az
  R3DSR-ben.
- **Kézzel kiszámolt elvárt értékek**, a levezetéssel a teszt kommentjében. Olyan helyzeteket választunk, ahol
  az eredmény papíron kijön: d = 2·ref inverz modellnél 0,5; teljesen jobbra pánozva (0, 1); középen √½;
  16384 · √½ / 32768 · 32768 = 11585,24 → 11585.
- **Darabolás-függetlenség:** ugyanaz egy hívásban és sok páratlan hosszúságú hívásban → bájtra azonos.
- **WAV kimeneti fájlok** a `build/test_output` mappába, meghallgatásra (pl. a teszt áthaladó forrása).
- Minden tesztet egyszer „eltörünk”: elrontjuk az őrzött kódot (pl. felcseréljük a bal és jobb csatornát,
  kihagyjuk a vágást), és megnézzük, hogy elbukik.
- Később: egy referencia-renderelés hash-e (pl. a `flyby` kimenetéé), hogy a nem szándékos változás azonnal
  látszódjon; és a WAV-betöltő fuzzolása.

## Mérföldkövek

| # | Tartalom | Állapot |
|---|---|---|
| 1 | CMake-projekt, mag (`a3dsr.h/.c`), WAV betöltő és író, mono források távolság szerinti csillapítással és equal-power pánozással, rámpázott erősítés, sztereó `float`/`int16` kimenet; kézzel számolt tesztek; `flyby` példa WAV-kimenettel | **kész** |
| 2 | ITD/ILD és fejárnyék-szűrő, közeli forrás szűkülő pánozása; Win32 demo waveOut-tal | |
| 3 | Fixpontos lejátszási pozíció, újramintavételezés (eltérő frekvenciájú pufferek, `pitch`), Doppler; hármas pufferelt paraméter-pillanatkép | |
| 4 | Elzárás és aluláteresztő, légköri csillapítás; sztereó és nem térbeli források | |
| 5 | Visszhang-busz: korai visszaverődések és egyszerű utózengés, hívó által adott memóriával | |
| 6 | Hangkorlát és prioritások, virtuális hangok | |
| 7 | Mérés és optimalizálás (változatok, SIMD-mentes gyors utak), README teljesítményoldallal; WASAPI példa; több szálon keverés bájtra azonos kimenettel | |

## Az 1. mérföldkő részletei

- `a3dsr.h` / `a3dsr.c`: `a3_init`, `a3_source_init`, `a3_distance_gain`, `a3_pan_gains`, `a3_mix_float`,
  `a3_mix_s16`, `a3_voice_finished`, vektor-segédek.
- Hangonként két ciklusváltozat: rámpázó és állandó erősítésű (a rámpa vége után csak az állandó fut).
- `a3dsr_wav.c` / `a3dsr_wav.h`: `a3_wav_load` (memóriából), `a3_wav_free`, `a3_wav_header`.
- Tesztek: `test_distance` (a modellek), `test_pan` (pánozás és irány), `test_mix` (keverés, vágás,
  kerekítés, ismétlés, leállás, újraindítás, rámpa, darabolás-függetlenség, WAV-kimenet), `test_wav`
  (kézzel összerakott fájlok minden formátumban és hibás fájlok).
- `examples/flyby.c`: egy hang (generált, vagy egy megadott WAV) balról jobbra elhalad a hallgató előtt;
  10 ms-onként frissített pozícióval, ahogy egy játék tenné.
- `examples/bench.c`: 64 mozgó forrás 60 másodpercnyi keverése. Első mérés (MSVC, Release, egy mag):
  ~71 µs hangonként egy másodpercnyi hangra, vagyis egy mag 1%-a ~140 hangot kever.
- A teszteket egyenként „eltörtük” (16 szándékos hiba: pánozás, vágás, kerekítés, rámpa, ismétlés, a vége,
  távolság-vágás, 24 bites bájtok, monóra keverés, kitöltő bájt, `data`-méret); mind elbukott, egy kivétellel:
  a float WAV NaN-védelme x64-en nem látszik, mert ott a `(int)NaN` véletlenül 0-ra jön ki int16-ként. A védelem
  marad, más CPU-n kell.
