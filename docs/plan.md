# A3DSR – terv

Tervdokumentum, 2026-12-06. Az A3DSR egy hordozható C99 szoftveres 3D hangmotor, az R3DSR testvére: ugyanaz a
szellem, csak képpontok helyett hangmintákat számol. Ez a jegyzet rögzíti, mit akarunk, mit nem, milyen sorrendben
épül fel, és hogyan ellenőrizzük.

Állapot: az **1–8. mérföldkő kész** (lásd a végén).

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

**Determinizmus és lebegőpont:** a mag nem használ `/fp:fast`-ot és nem enged FMA-összevonást (pragmával maga
kapcsolja ki, a CMake is átadja a `-ffp-contract=off`-ot; MSVC-n az alap `/fp:precise` sem von össze). A 8.
mérföldkőtől saját `cos`/`asin`/`acos`/`pow` függvényei vannak (a C-könyvtárakéi platformonként 1 ulp-vel
eltérnek), így a kimenet minden IEEE-s platformon bájtra azonos, nem csak ugyanazon (lásd a 8. mérföldkőnél).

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
- Több szálon keverés (7. mérföldkő): a hangokat szálanként szétosztjuk, **mindegyik hang a saját blokkpufferébe**
  (sávjába) keveredik, és egy szál adja össze őket **hang-index szerinti sorrendben** – így a lebegőpontos
  összeadás sorrendje ugyanaz, mint egy szálon, és a kimenet bájtra azonos. A sávokat a hívó adja, a szálakat is:
  a mag nem indít szálat. Részletek a 7. mérföldkőnél.

## Platformkimenet a magon kívül

- `examples/` alatt WAV-ba renderelő példák (1. mérföldkő: `flyby`).
- `win32_demo/` (2. mérföldkő mellett): egy Win32 ablak, ahol egérrel mozgatható a forrás, **waveOut**
  kimenettel (C-ből a legegyszerűbb, COM nélkül, 8 × 10 ms-os pufferrel). A 7. mérföldkőtől **WASAPI** shared
  módban (float, eseményvezérelt, ~20 ms), mert annak kisebb a késleltetése; a waveOut tartalék. A mag nem tud
  róluk.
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
- Referencia-hash (`test_reference`, 8. mérföldkő): két, mindent használó jelenet minden bájtja, minden platformon
  ugyanaz; és a WAV-betöltő fuzzolása (`fuzz_wav.c`: teszt és libFuzzer-cél).

## Mérföldkövek

| # | Tartalom | Állapot |
|---|---|---|
| 1 | CMake-projekt, mag (`a3dsr.h/.c`), WAV betöltő és író, mono források távolság szerinti csillapítással és equal-power pánozással, rámpázott erősítés, sztereó `float`/`int16` kimenet; kézzel számolt tesztek; `flyby` példa WAV-kimenettel | **kész** |
| 2 | ITD/ILD és fejárnyék-szűrő, forrássugár szerint szűkülő irány; Win32 demo waveOut-tal | **kész** |
| 3 | Fixpontos lejátszási pozíció, újramintavételezés (eltérő frekvenciájú pufferek, `pitch`), Doppler; hármas pufferelt paraméter-pillanatkép | **kész** |
| 4 | Elzárás és aluláteresztő, légköri csillapítás; sztereó és nem térbeli források | **kész** |
| 5 | Visszhang-busz: korai visszaverődések és egyszerű utózengés, hívó által adott memóriával | **kész** |
| 6 | Hangkorlát és prioritások, virtuális hangok | **kész** |
| 7 | Mérés és optimalizálás (változatok, SIMD-mentes gyors utak), README teljesítményoldallal; WASAPI példa; több szálon keverés bájtra azonos kimenettel | **kész** |
| 8 | Hordozhatóság: GCC/Clang figyelmeztetések nélkül, platformfüggetlenül bájtra azonos kimenet (saját matematika), referencia-hash teszt, fuzzolás és sanitizerek, CI Windowson, Linuxon és macOS-en (x64, x86, ARM), Cortex-M4 build | **kész** |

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

## A 2. mérföldkő részletei

Ami a tervhez képest változott, és miért:

- **A közeli forrás szűkülése nem a referenciatávolsághoz kötött, hanem a forrás saját sugarához**
  (`a3_source.radius`, alapból 0 = pont). A ref távolság játékbeli hangerő-beállítás (egy helikopteré lehet
  10 m), és ha azon belül szűkülne az irány, 5 m-re jobbra már csak félig szólna jobbról. A sugár viszont a hang
  fizikai mérete: azon belül a forrás körülvesz, az irány `d / radius` arányban a közép felé fogy (pánozás,
  ITD, fejárnyék, hátsó tompítás egyaránt).
- **A fejmodell kiváltja a pánozást, nem rátesz:** a valódi fejnél a túlsó fül mély hangokat szinte ugyanolyan
  hangosan hall; az equal-power pánozás teljesen oldalra viszont némítja. Fejmodellel ezért mindkét fül √½
  erősítést kap (középen ugyanolyan hangos, mint pánozva), és csak az ITD és a fejárnyék helyez el.
- **A fejmodell forrásonként kapcsolható** (`head_cues`: `A3_HEAD_ITD`, `A3_HEAD_SHADOW`, mindkettő), mert
  hangszórón (és zenénél, UI-hangnál) nem kell. 0 = az 1. mérföldkő pánozása, bájtra ugyanaz (a `bench`
  ellenőrzőösszege nem változott).

A modell:

- **ITD:** Woodworth-képlet, `(a / c) (θ + sin θ)`, θ = asin |pan|; alapból a = 0,0875 m, c = 343 m/s, így
  oldalról 0,66 ms (48 kHz-en 31,5 frame). Legfeljebb `A3_MAX_DELAY_FRAMES` = 64 frame.
- **A késleltetés a forrás saját pufferéből olvas**, két frame között lineárisan interpolálva: nincs
  késleltetővonal és hozzá memória. Blokkonként egy ablakba (`ctx.window`) gyűjtjük a hang mintáit a kurzor
  előtti 66 frame-mel együtt; a hang eleje előtt csend, ismétlődő hangnál (ha már körbeért) a vége. A
  késleltetés az erősítéssel együtt rámpázik, így a forrás átoldalazásakor sem ugrik.
- **Fejárnyék:** Brown és Duda (1998) egypólusú-egyzérusú polc-szűrője, `(1 + α s / 2ω) / (1 + s / 2ω)`,
  ω = c / a, bilineáris transzformációval: DC-n az erősítése pontosan 1, Nyquistnél pontosan α. α = 1,05 +
  0,95 cos(1,2 θ), θ a hang iránya és a fül tengelye közti szög: 2 (+6 dB) szemből, 0,756 elölről, 0,1 (−20 dB)
  150°-nál. Mivel b0 és b1 α-ban lineáris, α is rámpázik, olcsón.
- **Hátsó tompítás:** hátulról jövő hangnál mindkét fül α-ja még legfeljebb a felére csökken
  (`A3_REAR_SHADOW`) – a fülkagyló durva pótléka, hogy elöl és hátul ne szóljon ugyanúgy.
- **Egyszeri hang vége:** fejmodellel a hang a vége után még pontosan `A3_HEAD_TAIL_FRAMES` (66) frame-ig szól,
  hogy a késleltetett fül és a szűrők lecsengjenek; a pontos frame miatt a darabolás-függetlenség megmarad.
- Bekapcsoláskor (és újraindításkor) a szűrők csendből indulnak.

Tesztek (`test_head`, 59 ellenőrzés): a képletek kézzel számolt értékei; egy impulzus 2,5 frame-mel késleltetve
(fél-fél a két szomszéd frame-ben: 5793, 5793); csend a hang eleje előtt, és az ismétlés vége körbeérés után; a
késleltetés rámpája egy lineáris jelen, ahol az interpoláció pontos (1,875, 1,25, 0,625, 0), félbeszakítva is;
a szűrő DC-n (11585) és Nyquistnél minden irányból (11585, 1630, 4382, hátul 2191); a szűrő első válasza
újrabekapcsoláskor (22296); a farok vége; és bájtra azonos kimenet bármilyen darabolásnál, ismétlődő és egyszeri
hanggal is. A 17 szándékos hibából mindet elkapják (kettőt csak az utólag írt két teszt: a farok pontos vágását és
a félbeszakított késleltetés-rámpát).

Mérés (`bench`, 64 mozgó forrás): pánozva ~72 µs, fejmodellel ~440 µs hangonként egy másodpercnyi hangra
(egy mag 1%-a ~23 hangot kever). A fejmodell még nincs hangolva (rámpa alatt frame-enként hat paraméter, két
interpolált olvasás, két szűrő): a 7. mérföldkőben.

Win32 demo (`win32_demo/`): felülnézeti térkép, a hang egérrel húzható vagy körbe jár; H a fejmodell módjai
között vált, R a forrás sugarát (0 / 1 m), a nyilak a fejet fordítják. waveOut, 8 × 10 ms-os puffer, külön
hangszálon; a vezérlés hármas pufferrel, egyetlen atomi cserével jut át (a 3. mérföldkő pillanatképének
előfutára). `-selftest` kapcsolóval ablak nélkül, halkan 1,5 másodpercet lejátszik, és egy BMP-be kirajzolja,
amit az ablak mutatna.

## A 3. mérföldkő részletei

Ami a tervhez képest változott, és miért:

- **A pillanatkép nem a platformpéldában van, hanem egy külön, csak fejlécből álló fájlban** (`a3dsr_snapshot.h`):
  az atomi csere a fordító beépített műveletével megy (MSVC `_InterlockedExchange`, GCC/Clang `__atomic`, vagy
  C11 `stdatomic`), így bármelyik platformpélda használhatja, a mag (`a3dsr.c`) pedig továbbra is csak libc-t
  igényel. A három szelet indexe és egy „új” bit egy szóban van: a játék szála egy cserével adja át a hátsó
  szeletet, a hang szála egy cserével veszi át a középsőt, ha új. Egyik sem vár.
- **Hermite-interpoláció nincs**, csak lineáris: a 7. mérföldkőben mérjük, kell-e.

A modell:

- **Pozíció és lépés 32.32 fixpontos** (`uint64_t`): a lépés = (a puffer frekvenciája / a keverőé) · `pitch` ·
  Doppler, [1/16, 4] közé szorítva (`A3_MIN_STEP`, `A3_MAX_STEP`), a legközelebbi 2^-32-re kerekítve. Minden frame
  a saját pozícióján szól, utána lép. 44,1 kHz-es puffer 48 kHz-en egy másodperc után pontosan a 44100. frame-en
  áll (a teszt méri), mert nincs lebegőpontos összegzés.
- **A lépés is rámpázik**, mint az erősítés: `start + (cél − start) · k / R`, nulla felé csonkítva; a rámpa
  közben megszakítva az aktuális lépésből indul az új. Frame-enként nem osztunk: a hányados és a maradék
  lépésenként nő (a keverés így 418-ról ~280 µs-ra gyorsult, bájtra ugyanazzal a kimenettel). Hogy `|delta| · k`
  biztosan elférjen 64 biten, a rámpa legfeljebb `A3_MAX_RAMP_FRAMES` = 2^20 frame (48 kHz-en 21 s).
- **Két út:** ha a lépés a teljes blokkban pontosan 1, a hang egész frame-en áll és nincs fejmodell, az
  1. mérföldkő egyszerű, mintát másoló ciklusa fut (a pánozott `bench` ellenőrzőösszege nem változott). Minden
  más az általános úton megy: előbb kiszámolja minden frame pozícióját, aztán egy ablakba gyűjti a puffer
  azon frame-jeit, amelyeket ezek (és a késleltetett fül) olvasnak – a hang eleje előtt csend, ismétlésnél
  körbeérve –, végül lineárisan interpolál; a törtrész a fixpontos pozícióból jön, ezért egy lineáris jelen az
  eredmény pontos.
- **Az ITD a lépéssel szorzódik:** a késleltetés kimeneti frame-ekben értendő, a pufferben ennek a lépésszerese
  (dupla sebességnél 2,5 frame késés = 5 pufferframe). Rámpa közben a frame saját lépésével.
- **Doppler** az OpenAL képletével: u = egységvektor a forrástól a hallgató felé, tényező =
  (c − f · v_hallgató · u) / (c − f · v_forrás · u), ahol c = `speed_of_sound` (343), f = `doppler_factor` (1;
  0 kikapcsolja). A vetített sebességek legfeljebb c / f-ek; ha a nevező ≤ 0 (a forrás gyorsabb a hangnál),
  `A3_MAX_STEP`. A forrás a hallgatóban: 1.

Tesztek (`test_resample`, 81 ellenőrzés; `test_snapshot`, 13): egy 100 · n mintájú rámpán, ahol a lineáris
interpoláció pontos, a kimenet megmondja, hol szólt a frame. A Doppler kézzel számolt értékei (10/9, 10/11, 1,1,
1,25, a szorítások); 24 kHz, `pitch` 2 / 1,5 / 0,5, 96 kHz fél sebességgel = pontosan 1; az egyszeri hang vége;
ismétlés fél és dupla sebességgel, majd az egyszerű úton folytatva; a lépés rámpája (2000, 2125, 2275, 2450,
2650, 2850), félbeszakítva, és vissza 1-re két frame között; egy hármmal nem osztható rámpa pontos fixpontos
pozíciója (27 · 2^32 − 1); a rámpahossz korlátja; Doppler a keverésben; az ITD dupla sebességnél és a lépés
rámpája közben; nincs elcsúszás; bájtra azonos kimenet bármilyen darabolásnál. A pillanatkép tesztje a szeletek
logikáján túl két szálon 300 000 átadást ellenőriz: a hang szála soha nem lát félig írt szeletet, és az
átadások sorszáma sosem csökken.

A szándékos hibák (több mint húsz): mindet elkapják, egy kivétellel, amely egyenértékű (nem változtat a kimeneten): az
egyszeri hang a vége után az általános úton nem számol tovább pozíciót – ez csak gyorsítás. Két tanulság:

- Egy másik „túlélő” hiba (a blokk végi körbeérés kihagyása) azért nem bukott el, mert az a kód felesleges volt;
  kivettük, és ez megmutatott egy valódi hibát: az egyszerű út ismétlésnél a puffer végén 0-ra állította a
  kurzort maradékképzés helyett, így ha egy dupla sebességű hang a vég után állt meg, és 1-es sebességen
  folytatódott, frame-eket ugrott. Javítva, teszt is van rá.
- A lépés frame-enkénti, osztás nélküli számolását (hányados + maradék) három hibával törtük el (átvitel nélkül,
  irány nélkül, 0-ról indulva): mindet a pontos fixpontos pozíció tesztje fogja meg. Az ITD lépését a céllépésből
  véve csak az utólag írt „ITD a lépés rámpája közben” teszt bukik el.

Mérés (`bench`, 64 mozgó forrás, hangonként egy másodpercnyi hangra): pánozva ~76 µs (egy mag 1%-a ~130 hangot
kever), pánozva Dopplerrel, minden 10 ms-ban változó sebességgel ~280 µs (~35 hang), fejmodellel ~460 µs (~22
hang). Az általános út még nincs hangolva: a 7. mérföldkőben.

Példák: a `flyby` `-speed` kapcsolót kapott, és beállítja a forrás sebességét: 30 m/s-nál ×1,095-ről ×0,920-ra
esik a hangmagasság. A Win32 demo a saját hármas puffere helyett a `a3dsr_snapshot.h`-t használja; D kapcsolja a
Dopplert, a fel/le nyíl a keringés sebességét állítja, a pálya ellipszis (6 × 2,5 m), hogy a hang közeledjen és
távolodjon; a forrás sebessége az ablak utolsó néhány képkockájának elmozdulásából jön, így a gyorsan húzott hang
is elcsúszik.

## A 4. mérföldkő részletei

Ami a tervhez képest változott, és miért:

- **Az elzárást nem határfrekvenciával, hanem az 5 kHz-en megmaradó erősítéssel adjuk meg**, mint az OpenAL EFX
  (`A3_HF_REFERENCE`). Így az elzárás és a levegő egyszerűen összeszorzódik (két külön szűrő helyett egy), és ahol
  minden magas megmarad (1), ott az együttható pontosan 1, a szűrő nem fut – nincs ugrás 0 és a legkisebb elzárás
  között.
- **Az elzárás decibelben skálázódik:** az `occlusion` ∈ [0, 1] a kontextus két számát (`occlusion_gain`, alapból
  0,5 = −6 dB; `occlusion_hf`, alapból 0,1 = −20 dB 5 kHz-en) hatványozza, így 0,5-ös elzárás a decibelek fele.
- **A „nem térbeli” forrás a hallgatóhoz rögzített (`relative`) forrás**, mint az OpenAL `AL_SOURCE_RELATIVE`:
  (0, 0, 0)-ban középen, teljes erősítéssel szól, (1, 0, 0)-ban mindig jobbról, akárhová néz a hallgató. A hallgató
  saját helye, iránya és sebessége nem számít, az erősítése és a feje igen. Külön „nem térbeli” kapcsoló nem kell.
- **A sztereó puffer nem térbeli abban az értelemben, hogy nem pánozzuk és nincs fejmodellje**: a bal csatorna
  balra, a jobb jobbra megy, a távolság, az elzárás, a levegő, a `pitch` és a Doppler viszont hat rá. Egy
  sztereó hangot két virtuális forrásként elhelyezni (mint az OpenAL Soft ±30°-ban) nem kell zenéhez és
  UI-hangokhoz, ezekre készült.
- **A WAV-betöltő sztereóban is ad kész `a3_buffer`-t** (eddig csak monóban), a `channels` mezővel.

A modell:

- **A szűrő:** `y = a x + (1 − a) y1`, egypólusú aluláteresztő, DC-n az erősítése mindig 1. Az `a` együttható abból
  jön, hogy |H(w)| = g legyen az 5 kHz-es w-n (ha a Nyquist alacsonyabb, ott): b = 1 − a-ra b² − 2cb + 1 = 0,
  c = (1 − g² cos w) / (1 − g²), b = 1 / (c + √(c² − 1)) – így g → 1 felé sem veszít pontosságot. 20 kHz-en (w = π/2)
  g² = 0,2 pontosan a = 0,5-öt ad, ezért a tesztek ott futnak. g legalább `A3_MIN_HF_GAIN` (0,01, −40 dB), hogy a
  szűrő soha ne fagyjon be egy állandó értéken (a = 0 egyenáramot tartana).
- **A g:** `occlusion_hf ^ occlusion · air_hf_per_metre ^ d`, d a távolság legfeljebb `max_distance`-ig (ahol a
  távolság szerinti halkulás is megáll). `air_hf_per_metre` alapból 1 (nincs), az OpenAL-é 0,994.
- **Az együttható is rámpázik** (`A3_PARAM_LOWPASS`), lineárisan, mint az erősítés. Ezért egy új paraméter, nem kell
  külön rámpa-logika.
- **Bekapcsolás:** ha a szűrő eddig nem futott (az aktuális együttható pontosan 1) és most bezár, az első hallott
  frame-ből indul (`prime`): mintha nyitva futott volna, ahol a kimenete a bemenet. Csendből indítva egy hang
  közepén kattanna. Egy most induló hang viszont csendből indul, mert előtte valóban csend volt. A fejárnyék-szűrő
  bekapcsolása nem nullázza az aluláteresztőt.
- **Kikapcsolás:** a nyitó rámpa végéig fut, utána nem. `a = 1`-nél `a x + (1 − a) y1` pontosan x (ezért ez a
  forma és nem `y1 + a (x − y1)`), így mindegy, hogy a blokk melyik frame-jén nyílt ki: a darabolás-függetlenség
  megmarad.
- **Változatok:** az általános úton hangonként tíz ciklusváltozat van: mono (ITD × árnyék × aluláteresztő, 8) és
  sztereó (aluláteresztővel vagy anélkül, 2). Fejmodell nélküli monóban a két fül ugyanazt hallja, ezért egyetlen
  szűrő fut (és mindkét állapotba ír, hogy a fejmodell bekapcsolásakor folytatódjon). Az egyszerű, mintát másoló
  út csak akkor fut, ha a szűrő nyitva van; sztereóban is van egyszerű út.
- **A vége:** egyszeri hangnál a szűrőnek nincs farka (a fejmodellé marad): a lecsengés a hang végén levágódik,
  ami egy amúgy is elhalkuló hang végén nem hallatszik.
- Bekapcsolt új funkció nélkül a kimenet bájtra ugyanaz, mint a 3. mérföldkőben: a `bench` három régi
  ellenőrzőösszege nem változott.

Tesztek (`test_filter`, 50 ellenőrzés; `test_stereo`, 26): az együttható 20 kHz-en (0,5 és √3 − 1), a Nyquistnél
(10 és 8 kHz), 48 kHz-en visszamérve a frekvenciaválaszból; a forrás 5 kHz-es erősítése (elzárás, levegő,
`max_distance`, relatív forrás, alsó korlát); a szűrő válasza csendből egy Nyquist-hangra (8192, −4096, 6144, −5120,
…, a harmadához tart) és egy állandóra (DC-n 1); ugyanez levegővel és relatív forrással; az elzárás saját
erősítése; bezárás 4 frame-es rámpán egy hang közepén (16384, −8192, 7168, −4608, 5888, …), kinyitás (8212, utána
bájtra a régi hang, float-ban is), újra bezárás, rámpa nélkül; fejmodellel a két fül külön szűrője (szemből és
oldalról, 2 frame-es ITD-vel); a fejárnyék bekapcsolása futó szűrő mellett; bájtra azonos kimenet bármilyen
darabolásnál. Sztereóban: bitre visszajövő csatornák, nincs pánozás és fejmodell, távolság, fél és dupla
sebesség, 24 kHz, ismétlés és egyszeri vég mindkét úton, sebességváltás vissza az egyszerű útra, erősítés-rámpa,
csatornánként külön szűrő, WAV-ból betöltve; a relatív forrás a hallgatóval mozog, a hallgató sebessége nem
számít (a keverésben sem), a fejmodell a hallgató körül számol.

Szándékos hibák (28): mindet elkapják, egy kivétellel, amely ezeken az értékeken egyenértékű: a szűrő
`y1 + a (x − y1)` alakban (csak kerekítésben tér el, a teszt értékei pontosak mindkét alakban). Öt hiba elsőre
túlélte, ezekre utólag került teszt: egy közös szűrő fejmodellel (szemből a két fül ugyanazt hallja, oldalról
nem), a sztereó erősítés-rámpa az egyszerű úton, a keverés Dopplere a világbeli hallgatóval, a fejárnyék
bekapcsolása, amely az aluláteresztőt is nullázza.

Mérés (`bench`, 64 mozgó forrás, hangonként egy másodpercnyi hangra): pánozva ~74 µs, Dopplerrel ~275 µs,
mozgó falak mögött (a szűrő fut és rámpázik) ~280 µs (~36 hang egy mag 1%-ából), fejmodellel ~450 µs, álló
relatív sztereó forrás ~72 µs. Az elzárt hang most az általános úton megy, akkor is, ha 1-es sebességgel szól:
egy szűrős egyszerű út a 7. mérföldkő dolga.

Példák: a `flyby` `-wall` kapcsolója egy 10 m-es falat tesz a pálya közepére (2 m-en át fokozatosan): ahol a
leghangosabb lenne, ott tompa és feleakkora. A Win32 demóban W falat tesz a hang és a hallgató közé (0 / 0,5 / 1),
M egy relatív sztereó zenét kapcsol, amely forduláskor is a fejben marad; a szöveg mutatja, mennyi marad az
erősítésből és az 5 kHz-es magasakból.

## Az 5. mérföldkő részletei

Ami a tervhez képest változott, és miért:

- **A korai visszaverődések nincsenek szűrve**, csak késleltetve, halkítva és pánozva: hat koppintás egy
  késleltetővonalon. A szűrés (a falak elnyelése) a késő utózengés csillapításában van; külön szűrő a koppintásokon
  nem hallatszana annyit, amennyibe kerül.
- **A „szoba” egyetlen szám, a méret** (`room`, 1 = a Freeverb hosszai, 25–37 ms-os fésűk), és csak az
  inicializáláskor számít, mert a vonalak hossza a memóriát szabja meg. A lecsengési idő (`decay`, másodperc), a
  csillapítás és a két szint viszont bármikor állítható.
- **A visszacsatolást a lecsengési időből számoljuk**, nem a Freeverb `roomsize` szorzójából: minden fésű
  visszacsatolása 10^(−3 · hossz / (decay · frekvencia)), így mindegyik pontosan `decay` másodperc alatt csillapodik
  60 dB-t (mély hangokon; a csillapítás a magasakat hamarabb viszi el). Ez fizikai mennyiség, és a teszt meg is
  méri.
- **A küldés nem halkul a távolsággal** (alapból), mint az OpenAL EFX „room rolloff” 0-ja: egy szobában az
  utózengés mindenhol nagyjából egyformán hangos, ezért a távoli hang főleg utózengés – ez a távolság egyik fő
  jele. A `ctx->reverb_rolloff` ezt hangolja (a forrás saját modellje, a rolloff ennyiszerese).
- **A küldést az elzárás nem érinti, és a fejmodell meg az aluláteresztő előtt vesszük le**: a fal a forrás és
  a hallgató között van, nem a forrás és a szoba között. Ha a hang egy másik szobában szól, a játék a
  `reverb_send`-et veheti le. Sztereó forrásnál a két csatorna átlaga megy a buszra.
- **A szintek (`gain`, `early_gain`) rámpáznak**, mint a hangok erősítése (5 ms), hogy egy szobaváltás ne
  kattanjon; a lecsengés és a csillapítás azonnal hat (a visszacsatolás változása nem kattan).

A modell:

- A busz mono, blokkonként a kontextusban (`ctx->send`). Minden hang `forrás erősítés · hallgató erősítés ·
  reverb_send` arányban küld (plusz a `reverb_rolloff`-os távolság), a küldés erősítése is rámpázó paraméter
  (`A3_PARAM_SEND`). A hangok után a busz egyszer megy át a visszhangon, és a sztereó kimenete hozzáadódik a
  keveréshez.
- Korai visszaverődések: 4,3, 8,9, 13,7, 19,1, 24,7 és 31,3 ms (szorozva a mérettel), erősítésük 0,5-től 0,2-ig
  csökken, felváltva balra és jobbra pánozva (equal-power, mint a források).
- Késő utózengés az utolsó koppintástól (31,3 ms előkésleltetés), 1/8-os bemenettel: fülenként 8 párhuzamos fésű
  (a kimenetük egy egypólusú aluláteresztőn át megy vissza: ez a csillapítás, DC-n 1, így a mélyek a teljes
  visszacsatolást kapják), utánuk 4 soros Freeverb-mindentáteresztő (`b − x` ki, `x + b/2` vissza). A jobb fül
  vonalai 23 frame-mel hosszabbak (44,1 kHz-en), hogy a két fül ne ugyanazt hallja.
- Memória: a hívó adja, `a3_reverb_memory(frekvencia, méret)` lebegőpontos számot (48 kHz-en, 1-es méretnél
  ~29 000, 117 KB). A `a3_reverb_clear` elnémítja (szobaváltáshoz).
- Ha a kontextusnak nincs visszhangja, a küldés 0, és a hang az eddigi úton megy: bekapcsolt visszhang nélkül a
  kimenet bájtra ugyanaz, mint a 4. mérföldkőben. A küldő hang az általános úton szól (mint a szűrt); az általános
  úton így hangonként húsz ciklusváltozat van.

Tesztek (`test_reverb`, 34 ellenőrzés): a vonalak hossza és a memória 44,1 kHz-en (26 831 lebegőpontos szám,
fél frekvencián kétszeres mérettel ugyanannyi), a túl kicsi memória; egy impulzus korai visszaverődései pontosan a
helyükön és a két fül erősítésével (pl. 190 frame-nél 0,4755283 és 0,1545085), köztük csend; a késő utózengés első
visszhangjai (balra 2496 és 2568, jobbra 23 frame-mel később, pontosan 1/8); a visszacsatolás mindkét fülön;
állandó bemenetre a beállt szint mindkét fülön, csillapítással és nélküle ugyanaz (fésű: (x/8) / (1 − g),
mindentáteresztő: x); a lecsengési idő mérve (1 s-nál −60, 2 s-nál −30 dB másodpercenként, ±2 dB); a csillapítás
kevesebb farkat hagy; a szint rámpája, félúton megfordítva; az elnémítás. A keverőben: a küldés erősítése
(hallgató, `reverb_rolloff`, az elzárás nem számít, visszhang nélkül 0), és bájtra összevetve azzal, amit a
visszhang külön futtatva ad a küldött hangra: monó, fejmodellel (késleltetés nélküli küldés), elzárva (szűretlen
küldés), sztereó (a két csatorna átlaga), és egy elhalkuló küldés frame-ről frame-re; bájtra azonos kimenet
bármilyen darabolásnál.

Szándékos hibák (28): mindet elkapják, kettő kivételével, amelyek egyenértékűek (nem változtatnak a kimeneten): a
négy mindentáteresztő kimenetének előjele (négy előjelváltás kiejti egymást), és az első hívás szintjének
kezdőértéke (sosem olvassuk). Három elsőre túlélt, ezekre utólag került teszt: a jobb fül visszacsatolása a bal fül
hosszaiból, a félúton megfordított szint-rámpa a célértékből indulva, és az elhalkuló küldés, amely azonnal megáll.

Mérés (`bench`, 64 mozgó forrás): pánozva, mindegyik küld a visszhangba ~300 µs hangonként egy másodpercnyi
hangra (~33 hang egy mag 1%-ából), ebből maga a visszhang ~1,2 ms másodpercenként (egy mag 0,12%-a), a hangok
számától függetlenül. A küldő hangok az általános úton mennek: egy küldős egyszerű út a 7. mérföldkő dolga.

Példák: a `flyby` `-reverb` kapcsolója egy nagy csarnokon (méret 2, 2,5 s) viszi át a hangot: messze főleg
utózengés, közel főleg maga a hang. A Win32 demóban V kapcsol egy nagy szobát (2 s), amelybe a mozgatott hang
40%-ot küld.

## A 6. mérföldkő részletei

Ami a tervhez képest változott, és miért:

- **A választás nem minden blokkban fut**, hanem akkor, amikor valami, amitől függ, megváltozott (egy hang
  fontossága, egy indítás vagy leállítás, maga a korlát) – ezt a keverőhívás elején nézzük –, és minden 256.
  frame-nél az `a3_init` óta (`ctx->frame`). A blokkok ehhez a rácshoz igazodnak, egy hívás közepén is. Így a
  kimenet továbbra sem függ a darabolástól: egy hívás határán csak akkor választ újra, ha ott paraméter is
  változott. A rácspontokra azért van szükség, hogy egy véget ért hang helyét egy blokkon belül átvegye valaki.
- **Fontosság = prioritás × a hangosabbik a közvetlen erősítés (pánozás előtt: forrás · hallgató · távolság ·
  elzárás) és a visszhang-küldés közül.** A küldés azért számít, mert egy fal mögötti, de a szobában szóló hang is
  hallatszik. A 0, a negatív és a NaN prioritás 1-nek számít, így egy nullázott forrás is rendes forrás.
- **A néma (0 fontosságú) hang nem kap helyet**, akkor sem, ha van szabad: virtuális, csak halad. Korlát nélkül
  viszont minden hang szól, ahogy eddig, ezért korlát nélkül a kimenet bájtra ugyanaz, mint az 5. mérföldkőben (a
  bench ellenőrzőösszegei). A korlát legfeljebb `A3_MAX_VOICE_LIMIT` (1024); a 0 és a nagyobb érték azt jelenti,
  hogy nincs korlát.
- **Aki helyet veszít, a rámpán elhalkul, aki kap, felhangosodik**; de a hang, amely még egy frame-et sem szólt,
  rámpa nélkül indul el vagy marad csendben, mint bármely új hang. Az elhalkuló hang nem számít bele a korlátba,
  így egy pillanatra eggyel több szólhat. A félúton visszakapott hang onnan fordul vissza, ahol tart.
- **A visszatérő hang szűrői elölről indulnak**: a fejárnyék szűrője csendből (mint amikor bekapcsolják), az
  aluláteresztő az első hallott frame-ből (mintha végig futott volna); a késleltetése és a lépése onnan folytatódik,
  ahol tart.
- **A virtuális hang pontosan úgy halad, mint a hallható**: a pozíció léptetése külön függvény lett (`walk`),
  amelyet a keverés és a virtuális hang is használ. A virtuális hang így hurkol, gyorsul és lassul (pitch, Doppler,
  a lépés rámpája), és egy egyszeri hang akkor ér véget, amikor hallva is véget érne (a fejmodell utójátékával
  együtt). Amíg a lépése nem rámpázik, egy egész blokkot lép egyszerre: 32.32-ben a lépések egész számok, így
  ugyanoda ér.

A modell:

- `ctx->max_voices` (0: nincs korlát), `source->priority` (az `a3_source_init` 1-et ad), `a3_voice_state` (leállt,
  szól, elhalkul, virtuális; a már elhalkult hang virtuális).
- A hang állapota (`state`): szól (0, a nullázott hang is), elhalkul (a célja a forrás paraméterei, de az erősítés és
  a küldés 0), virtuális (nem keverjük, csak léptetjük). A forrás kért paramétereit (`asked`) a hang megőrzi, hogy egy
  rácsponton, hívás nélkül is be tudjon lépni.
- A legjobb K hangot egy K méretű min-kupac adja (O(N log K)), a kupac helye a kontextusban van. A holtversenyt a
  kisebb index nyeri. A választás idempotens: ugyanazokkal a fontosságokkal újra futtatva semmit sem változtat.

Tesztek (`test_limit`, 128 ellenőrzés): erősítés szerint pontosan a két hangosabb szól (bájtra), a prioritás
felülírja az erősítést, a 0, a negatív és a NaN prioritás 1, holtversenyben az első K; a néma hang szabad hely mellett
is virtuális; a küldés számít (elzárva 0,5 közvetlen, 0,8 küldés), visszhang nélkül már nem. A kupac 400 véletlen
körben ugyanazt választja, mint a nyers erő (holtversenyekkel, leállított hangokkal, változó korláttal). Az
elhalkulás és a felhangosodás frame-ről frame-re (8192 · (1 + k/4): 10240, 12288, 14336, 16384), két hívásra
bontva is; a félúton visszafordított átúszás (11776-tól 8192-ig); az új hang teljes erővel indul, akkor is, ha
mást szorít ki; szabad helyre a többit nem zavarva. A virtuális hang ott tér vissza, ahol hallva tartana (a
rámpabufferen 50 n, a 10. frame-től; pitch 2-n a 20.-tól), és két kontextusban összevetve pozícióra, rámpára,
lépésre és végére ugyanúgy halad, mint a hallható: hurkolva, egyszeri hangként, és fejmodellel (utójátékkal),
változó pitch-csel és Dopplerrel. A belépés részletei: a még nem szólt hang teljes erővel jön, az aluláteresztő
előkészítve (DC azonnal átmegy), a fejárnyék csendből indul (az első frame a polc ugrásválasza), a lépés rámpája
1,5-ről folytatódik (21,875-nél tart). A véget ért egyszeri hang helyét a 256. frame-nél veszi át a hurok,
bárhogy darabolva; a virtuális egyszeri hang is véget ér; a korlát ki- és bekapcsolása. Bájtra azonos kimenet
bármilyen darabolásnál egy mozgó, újrainduló, fejmodelles, visszhangos jelenetben.

Szándékos hibák (39): mindet elkapják, kettő kivételével, amelyek egyenértékűek: a virtuális hangok keverése 0
erősítéssel (ugyanaz a kimenet, csak drágább), és a prioritás beállítása az `a3_source_init`-ben (a 0 is 1-nek
számít). Négy elsőre túlélt, ezekre utólag került teszt: a még nem szólt hang felhangosodása belépéskor, a szűrők
nullázása, az aluláteresztő előkészítése és a lépés rámpájának folytatása belépéskor.

Mérés (`bench`, 64 mozgó forrás minden fejmodellel, 16 hallható): ~160 µs forrásonként egy másodpercnyi hangra,
harmada annak, mintha mind a 64 szólna (~464 µs). A 48 virtuális hang, az elhalkulások és a választás (a források
minden hívásban mozognak, így minden hívásban választ) ~40%-ot tesznek a 16 hallható költségéhez.

Példák: a Win32 demóban L kapcsol egy 16 csiripelésből álló, körülötted sodródó tömeget: ki, mind hallható, vagy
6-os hangkorlát. Ilyenkor a mozgatott hang 4-es prioritású, a zene hangos, így a maradék 4 helyet a 4 legközelebbi
csiripelés kapja; a térképen a hallható világos, a virtuális sötét.

## A 7. mérföldkő részletei

Ami a tervhez képest változott, és miért:

- **Minden gyorsítás bájtra azonos kimenetet ad**: a bench ellenőrzőösszegei a 6. mérföldkő óta nem változtak, és
  a tesztek ugyanazokat az elvárt értékeket kapják. SIMD-utasítás nincs (a mag hordozható C99 maradt); a nyereség
  abból jön, hogy az általános út kevesebbet számol, ott, ahol a végeredmény úgyis ugyanaz.
- **Az általános út változatai** két ciklusra bomlanak: amíg valamelyik paraméter rámpázik, frame-enként számol
  (csak azokat a paramétereket, amelyeket az adott változat használ, és csak azokat, amelyek még rámpáznak); utána
  egy állandó paraméterű ciklus fut. A szűrők együtthatói (fejárnyék, hátsó árnyék, aluláteresztő) a cikluson kívül
  készülnek el.
- **Egész olvasás:** ha a hang pontosan 1-es lépéssel jár, egész frame-en áll, és a lépése nem rámpázik (vagy a
  rámpa már véget ért), az ablakból közvetlenül olvas (`window[base + i]`), interpolálás nélkül. Ez ugyanaz, amit
  a 0 törtrészű lineáris olvasás adna, csak nem szoroz. Ez segít a fal mögötti, a visszhangba küldő és a
  fejmodelles hangoknak, amelyek eddig csak a szűrő vagy a küldés miatt jártak az általános úton.
- **A léptetés (`walk`) rövidítése:** ha a lépés nem rámpázik, és a blokk nem érheti el a puffer végét (vagy a hang
  hurkol), a pozíciók egyszerű összeadással jönnek, frame-enkénti végellenőrzés nélkül. Az ablak feltöltése
  (`fill_window`) futamokban alakít a puffer végéig (és a hurok elejéről), nem frame-enként ellenőriz.
- **A késleltetés lépésre váltása** (`delay_at_step`) `int64`-en át konvertál (`double` → `int64` → `uint64`): MSVC
  x64-en a `double` → `uint64` konverzió lassú, és a késleltetés úgyis jóval kisebb 2⁶³-nál.
- **Mért nyereség** (`bench`, 64 mozgó forrás, µs forrásonként egy másodpercnyi hangra, előtte → utána):
  Doppler 275 → ~172, fal mögött 280 → ~150, minden fejmodell 450 → ~330, visszhangba küldve 300 → ~140,
  fejmodell 16 hallhatóval 160 → ~110. Az egyszerű út (pánozott és sztereó, ~75) nem változott: az eddig is csak
  másolt és szorzott.
- **Hermite-interpoláció nincs**, a lineáris marad. A lineáris olvasás átlagos csillapítása sinc²(f / fs):
  48 kHz-en 10 kHz-nél kb. −1,3 dB, 15 kHz-nél kb. −2,9 dB, és csak akkor, ha a hang frame-ek között olvas (pitch,
  Doppler, más frekvenciájú puffer); a saját frekvenciáján, egész frame-en szóló hang bitre pontos. Játékhangoknál
  ez nem hallható különbség, a 4 pontos Hermite viszont kétszer annyi olvasást és szorzást kérne minden ilyen
  frame-re. Ha egyszer kell, külön változatként jöhet.

Több szálon keverés:

- **A mag nem indít szálat**, és nem zár: a hívó szálai keverik egy blokk hangjait, egymás mellett. A blokk-API:
  `a3_mix_begin(ctx, frames)`, majd amíg `a3_block_begin(ctx)` > 0: minden szál `a3_block_mix(ctx, worker, first,
  count)` a saját hangtartományára, és ha mind kész, egy szál `a3_block_end_float` / `_s16`. Az `a3_mix_float` /
  `_s16` maga is így megy, egy tartománnyal.
- **Szálanként egy `a3_worker`** (az ablak és a pozíciók, kb. 12 KB): ez eddig a kontextusban volt, most a
  kontextusnak is van egy, az egyszálú keveréshez.
- **A 0-tól induló tartomány közvetlenül a blokkba keveredik**, a többi minden hangja a saját sávjába
  (`ctx->lanes`, hangonként `A3_LANE_FLOATS` float: sztereó keverés és küldés, a hívó memóriája). A blokk végén a
  sávok hang-index szerinti sorrendben adódnak a blokkhoz. Egy hang egy frame-en csatornánként egyetlen tagot ad a
  keveréshez, így a sávban 0 + tag = tag, és a blokkhoz ugyanabban a sorrendben adódik, mint egy szálon. (A
  blokk soha nem −0, mert +0-ról indul, így egy +0-s sáv hozzáadása sem változtat semmin.) A hangkorlát választása
  és a visszhang a blokk elején, illetve végén, egy szálon fut.
- **Sávok nélkül** a tartományokat egy szálon, sorrendben kell keverni (ez is bájtra azonos); fordított sorrendben
  már nem az.
- **Skálázódás** (64 hang minden fejmodellel, a `bench` falióra-ideje, egy szálhoz képest): 2 szál ×1,4, 4 szál
  ×1,9, 8 szál ×2,2. A korlát az, hogy egy blokk (legfeljebb 256 frame) egy szálon is csak ~80 µs munka: minden
  blokkban össze kell hangolni a szálakat, a sávok összeadása (8 szálon ~12 µs blokkonként) egy szálon fut, és a
  sávok magok között vándorolnak. A szálaknak ébren kell lenniük: ha minden blokknál alvásból kell felkelteni őket,
  az annyiba kerül, amennyit nyernek. Ezért a példa szálkészlete (`examples/threads.h`, Win32 feltételváltozóval és
  POSIX pthreads-szel) alvás előtt pörög egy kicsit. A szálak tehát sok drága hangnál érik meg (fejmodell, Doppler,
  szűrők), néhány egyszerű hangot jobb egy szálon keverni.

Hangkimenet:

- **WASAPI a Win32 demóban**: shared mód, eseményvezérelt, 48 kHz sztereó float (`AUTOCONVERTPCM`, a Windows
  alakítja az eszköz formátumára), 20 ms puffer (a gyakorlatban ~22 ms). Minden eseménynél annyi frame-et kever
  közvetlenül az eszköz pufferébe, amennyi hely van; a változó méret nem számít, mert a kimenet darabolásfüggetlen.
  Ha a WASAPI nem indul, vagy `-waveout` kéri, a waveOut megy (80 ms). A szöveges sor és az önteszt jelentése
  megmondja, melyik szól, és mennyit pufferel.
- **`docs/platforms.md`**: bekötés SDL 2-be, miniaudióba, WASAPI-ba, waveOut-ba és egy MCU I2S DMA-jába (két
  félpuffer, a kontextus mérete), és a több szálon keverés.

Tesztek (`test_threads`, 25 ellenőrzés): a blokkok a 256-os rácshoz igazodnak (a 100. frame-től 156, 256, 188); a
sáv tartalma pontosan a hang (0,25 · 0,25) és a küldése; egy mozgó, újrainduló, fejmodelles, szűrős, visszhangos,
hangkorlátos 40 forrásos jelenet bájtra ugyanaz 1, 2, 3, 5 és 8 tartományra osztva (üres, túlnyúló és fordított
sorrendű tartományokkal), 16 bites kimenettel, sávok nélkül sorrendben, és valódi szálakon (2, 5, 8). A
`test_resample` két új esete a rövidítéseket őrzi: az 1-re rámpázó lépés frame-jei még interpolálva (20, 21,875,
23,625, …), és az erősítés rámpájának utolsó frame-je (0,15 → 0,7 float-ban 0,6999999-re ér, utána a cél).

Szándékos hibák (66: a 6. mérföldkő 39 hibája az új kódhoz igazítva és 27 új): mindet elkapják, kettő kivételével,
amelyek egyenértékűek, ugyanazok, mint a 6. mérföldkőben (a virtuális hangok keverése 0 erősítéssel, a prioritás
beállítása az `a3_source_init`-ben). Az újak a blokk-API-t (a rácshoz igazítás, a sávok törlése, sorrendje,
küldése, a tartományok határai, a kimenet helye a hívásban) és a rövidítéseket őrzik (az egész olvasás mono, sztereó
és késleltetett küldés esetén, az álló paraméterek a célból, a léptetés rövidítése a puffer végénél és a rámpa
alatt, a futamos ablaktöltés). Három elsőre túlélt; ezekre került a `test_resample` két új esete: az egész olvasás,
amíg a lépés még rámpázik, a rámpa egy frame-mel rövidebb vége, és a léptetés rövidítése, amely túlszalad a
rámpán.

Mérés: a README teljesítményoldala az új számokkal és a szálak skálázódásával.

## A 8. mérföldkő részletei

A cél: ami eddig csak Windowson, MSVC-vel fordult és futott, az fusson és ugyanazt adja mindenhol.

- **GCC 15 és Clang 21 (Linux, WSL) figyelmeztetés nélkül** fordítja, a `-Wall -Wextra`-n túl
  `-Wpedantic -Wshadow -Wconversion`-nel is. Ehhez: az `a3_buffer` kezdőértékei a tesztekben megkapták a `channels` mezőt, a
  tesztek nem használt segédfüggvényei `unused` jelölést, és két `int` → `float` konverzió kiírt lett.
- **Linuxon a kimenet nem volt bájtra azonos a Windowsossal.** A bench régi ellenőrzőösszege ezt el is takarta:
  10 ms-onként csak két mintát vett bele. Az ok: a C-könyvtárak `cosf`, `asinf`, `acosf`, `powf` és `cos`
  függvényei 1 ulp-vel eltérnek egymástól, az MSVC-é és a glibc-é a bemenetek 0,07–6,5%-ánál (2 millió bemeneten
  mérve). Döntés: **a mag saját függvényeket kapott**, csak `+`, `−`, `×`, `÷`, `sqrt` és pontos konverziók
  felhasználásával, ezeket az IEEE 754 mindenhol ugyanúgy kerekíti:
  - a `float`-osak (cos, asin, acos) a Cephes polinomjai (Stephen L. Moshier), 1,5, 2,4 és 1,3 ulp-n belül;
  - a `pow` double-ben számol, e^(e · ln b) alakban: az ln az atanh sorával a [√½, √2) mantisszán, az e^x
    Cody–Waite-redukcióval és Taylor-sorral. Mindenhol a helyesen kerekített float-ot adta (0,5 ulp);
  - a `cos` double-ben (az aluláteresztő együtthatójához) 1,1 · 10⁻¹⁶-on belül.

  A sorok együtthatói táblában vannak, hogy egyik tag se osszon, és a kitevőt meg a mantisszát bitművelet
  bontja szét (`frexp`/`ldexp`/`floor` hívás nélkül). Így a fal mögötti hangok (hívásonként két `pow`) ugyanolyan
  gyorsak maradtak, mint a könyvtárival (~154 µs, korábban ~150). A függvények hangonként és keverőhívásonként
  egyszer futnak, nem mintánként. A kimenet ezzel egyszer, 1 ulp-nyit változott: a bench ellenőrzőösszegei
  újak (most már minden mintát lefednek, és a bench a forrásokat is libm nélkül mozgatja).
- **FMA-összevonás:** az `a3dsr.c` pragmával maga kapcsolja ki (Clang: `STDC FP_CONTRACT OFF`, GCC: `optimize`,
  MSVC: `fp_contract(off)`), így más build-rendszerben is biztonságos. A CMake a teszteknek és a példáknak is
  átadja a `-ffp-contract=off`-ot, mert az ARM64-en alapból összevonna, és a jeleneteik is legyenek mindenhol
  ugyanazok.
- **32 bites MSVC:** a `FLT_EVAL_METHOD` 0, mégis eltért a fejárnyék. Az x86 hívási konvenció a float visszatérési
  értéket az x87 `ST0` regiszterében adja, és az MSVC a hívó aritmetikáját (`1.05f + 0.95f * cos_f(...)`) ott
  végezte, 53 bites pontossággal, float-ra kerekítés nélkül (a `/fp:precise` ezt megengedi, a `/fp:strict` sem
  segít). Ezért ott a mag float-ot vagy double-t visszaadó belső függvényei `__vectorcall`-ok (az SSE-regiszterben
  adnak vissza); a publikus függvények vékony burkolók. Utána a mag 32 bites kódjában nincs x87-es aritmetika.
- **A feltételek** (README, Portability): IEEE float és double a saját pontosságukon (az x87 nem), nincs
  FMA-összevonás és `-ffast-math`, és a keverő szálán nincs FTZ/DAZ (a denormálisok nullázása).

Tesztek és eszközök:

- **`test_reference`**: hash-ek, amelyeknek minden platformon egyezniük kell. Benne vannak a segédfüggvények sok
  bemeneten (pánozás, fejárnyék, ITD, mind a négy távolságmodell, aluláteresztő öt frekvencián, elzárás és levegő,
  a visszhang hosszai), és két mindent használó jelenet minden bájtja: 32 forrás három frekvenciájú mono és egy
  sztereó pufferrel, fejmodell, forrássugár, pitch és Doppler, fal és levegő, visszhang, hangkorlát, indítás,
  leállítás és újraindítás, mozgó és forduló hallgató, egyenetlen hívásméretek, float és 16 bites kimenet, 48 és
  44,1 kHz. A jeleneteket libm nélkül állítja elő: LCG és szorzással forgatott oszcillátorok. Ha a mag kimenete
  szándékosan változik, a teszt kiírja az új hash-eket.
- **`fuzz_wav.c`**: a WAV-betöltő ellenőrzése. libFuzzerrel (`-DA3DSR_FUZZ=ON`, Clang) fuzz-cél; enélkül teszt,
  amely 8 érvényes WAV-ot (PCM 8/16/24/32, float, extensible) mutál rögzített sorrendben: bitbillentés,
  szélsőértékek, véletlen 32 bites méretek, levágás, beszúrás. Minden bemenetet pontosan akkora foglalásba
  másol, hogy a túlolvasást az ASan elkapja. Sikeres betöltésnél ellenőrzi, hogy a puffer stimmel (minden mintát
  végigolvas, és meg is szólaltatja). 200 000 mutáció fél másodperc. Hibát nem talált (2 millió mutáció ASan alatt
  is tiszta); az egyetlen elsőre talált „hiba” a saját mutálómban volt (0 bájtra vágás után maradékos osztás
  nullával).
- **`-DA3DSR_SANITIZE=ON`**: minden ASan-nel és UBSan-nel. GCC-vel minden teszt tiszta, a float → int
  túlcsordulás-ellenőrzéssel is. Egy valódi hibát talált, a `test_head`-ben: a fejkörözés WAV-ja 6000 frame-es
  puffert mondott egy 2048 elemű tömbre (a 2. mérföldkő óta), a keverő a tömb után olvasott. Javítva, a kattogás
  saját pufferrel.
- **CI** (`.github/workflows/ci.yml`, GitHub Actions):
  - minden tesztet futtat Windowson (MSVC: x64, x86, ARM64), Linuxon (GCC és Clang x64-en, GCC x86-on SSE2-vel,
    ARM64-en és 32 bites ARM-on QEMU-val) és macOS-en (Apple Clang, ARM64);
  - a sanitizereket GCC-vel és Clanggel, 3 millió mutációval;
  - egy perc libFuzzert;
  - egy Cortex-M4F buildet (`arm-none-eabi-gcc`, `-Werror`).

  Helyben ki van próbálva: Windows x64 és x86 (MSVC), Linux x64 (GCC, Clang, GCC + sanitizerek). Az ARM-os, a
  macOS-es, a Clang-sanitizeres, a libFuzzeres és a Cortex-M buildet csak a CI futtatja.

Szándékos hibák (17, a saját matematikára és a hívásaira): mindet elkapják, három kivételével. A `log` a mantissza
felezése nélkül is 10⁻¹³-on belül marad, ez float-ban nem látszik. A `pow` az 1-es kitevő rövidítése nélkül is
b-t ad. A könyvtári `powf` az MSVC-n ezeken a bemeneteken szintén helyesen kerekít, ezt csak más platform (a CI)
fogja meg. A könyvtári `cosf`, `asinf` és `acosf` visszacserélését a referencia-hash elkapja.
