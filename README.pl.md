# fpvDROID na macOS (Docker + WebUSB)

[English](README.md) · **Polski**

Oglądaj **analogowy obraz FPV** z drona na Macu, w przeglądarce, za pomocą taniej karty Wi-Fi na USB użytej jako
odbiornik radiowy. Potocznie: **„zhakowany stream FPV”**. Widzisz obraz z kamery drona bez jego gogli.

Ten projekt bierze [fpvDROID](https://github.com/Auburn/fpvDROID), androidowy odbiornik analogowego i HDZero FPV, oraz:

- uruchamia jego odbiornik jako **aplikację webową na macOS**, budowaną i serwowaną przez **Dockera**;
- dodaje **monitor ELRS 2,4 GHz** (eksperymentalny), który wykrywa łącza sterowania ExpressLRS na tej samej karcie;
- wyjaśnia posiadaczom **ALFA AWUS036ACH**, dlaczego ta karta nie zadziała.

> **Czy to hakowanie?** Nie bardzo. Analogowy obraz FPV (i HDZero) jest nadawany **bez szyfrowania**: każdy
> odbiornik ustawiony na ten kanał pokazuje obraz. Dokładnie tak działają gogle widzów na zawodach. Niczego się tu
> nie łamie ani nie obchodzi. Sprytne jest tylko to, że karta Wi-Fi zamienia się w odbiornik, który odbiera sygnał
> wideo. Zobacz [uwagi prawne](#uwagi-prawne).

---

## Spis treści

1. [Czego potrzebujesz](#czego-potrzebujesz)
2. [Szybki start](#szybki-start)
3. [Jak działa „zhakowany stream FPV”](#jak-działa-zhakowany-stream-fpv)
4. [Monitor ELRS 2,4 GHz (eksperymentalny)](#monitor-elrs-24-ghz-eksperymentalny)
5. [Aplikacja na Androida](#aplikacja-na-androida)
6. [Struktura projektu i budowanie](#struktura-projektu-i-budowanie)
7. [Uwagi prawne](#uwagi-prawne)
8. [Autorzy i licencja](#autorzy-i-licencja)

---

## Czego potrzebujesz

- Maca (Apple Silicon lub Intel) z **Docker Desktop** oraz przeglądarki **Chrome lub Edge**. Safari i Firefox nie
  mają WebUSB.
- Karty Wi-Fi na USB z układem **Realtek RTL8812BU**, w porcie **USB 3**:

| Karta | ID USB | Stan |
|---|---|---|
| TP-Link Archer **T3U Plus** (AC1300) | `2357:0138` | **Działa** (obraz sprawdzony z tym projektem na Macu z Apple Silicon) |
| TP-Link Archer T4U v3 | `2357:0115` | Działa (testy fpvDROID) |
| TP-Link Archer T3U | `2357:012d` | Powinna działać (ten sam układ) |
| Dowolna RTL8812BU (np. Comfast CF-812AC) | `0bda:b812` | Działa (karta, na której rozwijany jest fpvDROID) |
| **ALFA AWUS036ACH** | `0bda:8812` | **Nie zadziała** (niżej wyjaśnienie) |

### Dlaczego ALFA AWUS036ACH nie zadziała

AWUS036ACH ma układ **RTL8812AU** (Realtek „Jaguar1”). Nazwy są podobne, ale aplikacja potrzebuje **RTL8812BU**
(Jaguar2). Odczytuje surowe próbki radiowe z bloku analizatora logicznego, który mają tylko nowsze układy, a 8812AU
go nie ma. Ma też inny procesor wbudowany w układ. Żadne oprogramowanie nie doda brakującego sprzętu. Jeśli
wybierzesz AWUS036ACH w przeglądarce, strona to wyjaśni.

---

## Szybki start

```sh
git clone https://github.com/pjsig30/fpvdroid-macos-docker.git
cd fpvdroid-macos-docker
./start-macos.sh        # = docker compose up -d --build, potem otwiera http://localhost:8080 w Chrome
```

1. **Pierwsze budowanie trwa 10–30 minut**: kompiluje odbiornik z C++ do WebAssembly, na Apple Silicon w emulacji
   x86. Kolejne uruchomienia trwają sekundy.
2. Podłącz kartę i kliknij **Connect**. Wybierz „802.11ac NIC” i zezwól na dostęp.
3. Jeśli strona napisze, że karta uruchomiła się ponownie w trybie USB 3, kliknij **Connect** i wybierz ją jeszcze raz.
4. Aplikacja **skanuje** 5,36–5,95 GHz i pokazuje najsilniejszy obraz analogowy. Przycisk ⚙ skanuje ponownie
   i pokazuje wszystkie znalezione kanały. **F** przełącza pełny ekran.

Zatrzymanie: `docker compose down`.

Uwagi:

- Otwieraj stronę jako **`http://localhost:8080`**. WebUSB działa tylko w bezpiecznym kontekście, a `localhost` się
  do niego zalicza. Port jest przypięty do `127.0.0.1`, więc serwer nie jest widoczny w Twojej sieci.
- Wersja w przeglądarce odbiera z szybkością **20 MS/s** (najwięcej, ile przeniesie WebUSB), co wystarcza na
  **obraz analogowy**. HDZero potrzebuje 40 MS/s, co osiąga tylko aplikacja na Androida.
- macOS nie potrzebuje sterownika: przeglądarka przejmuje kartę bezpośrednio.

---

## Jak działa „zhakowany stream FPV”

### 1. Co nadaje dron

Nadajnik wideo (VTX) analogowego drona FPV bierze z kamery **sygnał kompozytowy** (NTSC lub PAL) i **moduluje go
częstotliwościowo (FM)** na nośnej 5,8 GHz. Kanały są ustandaryzowane (pasma A, B, E, F, R (Raceband) i L
(Lowband)), bez szyfrowania i bez parowania. Dlatego każde gogle na tym samym kanale pokazują ten sam obraz.

### 2. Karta Wi-Fi jako odbiornik radiowy

Zwykle karta Wi-Fi oddaje komputerowi tylko gotowe pakiety Wi-Fi. fpvDROID używa dwóch projektów open source, żeby
RTL8812BU oddawał zamiast tego **surowe próbki radiowe (I/Q)**:

```
 VTX drona ──5,8 GHz FM──► antena ─► RTL8812BU
                                       │  tor radiowy + przetwornik A/C (12-bit I/Q)
                                       │  analizator logiczny ──► bufor pierścieniowy w pamięci TX FIFO układu
                                       │  mały program MIPS na procesorze układu wysyła kolejne banki po 64 KiB
                                       ▼
                                   transfery USB bulk ─► komputer: do 40 milionów próbek/s
```

- **[devourer](https://github.com/OpenIPC/devourer)** to sterownik działający w przestrzeni użytkownika. Uruchamia
  układ (firmware, ustawienia radia, strojenie) bez systemowego sterownika Wi-Fi.
- **[wifi-sdr](https://github.com/snokvist/wifi-sdr)** wykorzystuje funkcję diagnostyczną układu, **analizator
  logiczny**, który potrafi zapisywać próbki z przetwornika do pamięci układu. Ładuje maleńki program na wbudowany
  procesor MIPS (tylko do RAM, nic nie jest flashowane), który przesyła tę pamięć do komputera, bank po banku.

W efekcie powstaje tanie **radio programowe (SDR)**: około 18 MHz (przy 20 MS/s) lub 36 MHz (przy 40 MS/s) pasma
wokół dowolnej częstotliwości, którą układ potrafi dostroić.

### 3. Z próbek z powrotem do obrazu

Dekoder fpvDROID (C++, `native/dsp` w fpvDROID) robi programowo to, co analogowy odbiornik robi sprzętowo:

1. **Skan**: przegląda pasma FPV i szuka „pilotów”, czyli garbów energii, które przechodzą test na impulsy
   synchronizacji wideo.
2. **Strojenie** na wybrany kanał (środek sprzętowy jest trochę obok kanału, żeby filtr DC układu nie zjadał obrazu).
3. **Demodulacja FM**: zmiana fazy między próbkami odtwarza sygnał kompozytowy.
4. **Synchronizacja**: znalezienie impulsów synchronizacji poziomej (linie) i pionowej (półobrazy), które mówią, gdzie
   zaczyna się każda linia i każdy obraz.
5. **Kolor**: zatrzaśnięcie na sygnale burst (NTSC lub PAL), oddzielenie jasności od koloru filtrem grzebieniowym
   i zamiana na RGB.
6. **Usuwanie przeplotu** i rysowanie linia po linii, w miarę dekodowania (małe opóźnienie).

W tym projekcie cały ten łańcuch to ten sam kod C++, **skompilowany do WebAssembly**. Backend Emscripten biblioteki
libusb rozmawia z kartą przez **WebUSB** w Chrome, a Docker tylko buduje aplikację i serwuje stronę:

```
 Docker (budowanie + serwer)             Chrome / Edge na Macu
 ┌──────────────────────────┐  http://   ┌───────────────────────────────────────────┐   WebUSB   ┌──────────────┐
 │ emsdk: C++ → .wasm       │ localhost  │ app.js (UI) + worker.js                   │ ─────────► │ RTL8812BU    │
 │ node: serve.mjs + COOP/  │ ─────────► │ fpvdroid.wasm: dekoder, radio, wifi-sdr,  │            │ karta USB    │
 │       nagłówki COEP      │   :8080    │ devourer, libusb (backend WebUSB)         │            └──────────────┘
 └──────────────────────────┘            └───────────────────────────────────────────┘
```

Kontener w ogóle nie dotyka USB: Docker Desktop na macOS nie potrafi przekazać urządzeń USB do kontenera, więc do
karty sięga przeglądarka.

### 4. Co da się zobaczyć, a czego nie

| System | Szyfrowany? | Tutaj |
|---|---|---|
| Analogowe FPV (NTSC / PAL) | Nie | **Obraz w kolorze** (web i Android) |
| HDZero | Nie (własny format cyfrowy) | Obraz tylko w **aplikacji na Androida** (wymaga 40 MS/s) |
| DJI (O3, O4, V1/V2), Walksnail Avatar | **Tak** | Widoczne jako sygnały na widmie, **nie da się ich zdekodować** |

---

## Monitor ELRS 2,4 GHz (eksperymentalny)

ExpressLRS (ELRS) to popularne łącze sterowania między aparaturą pilota a dronem. Monitor stroi tę samą kartę na
2,4 GHz i próbuje **wykryć** łącze ELRS oraz je opisać. **Niczego nie dekoduje ani nie steruje.**

Kliknij **ELRS 2.4 GHz** na karcie startowej (albo **ELRS 2.4** podczas oglądania obrazu). **Back to video** wraca
do odbiornika wideo.

- **Widmo i wodospad** 2398–2486 MHz, z zaznaczonymi kanałami Wi-Fi 1, 6 i 11. **Watch** słucha jednego okna
  ~18 MHz. **Sweep band** przechodzi przez całe pasmo w czterech oknach.
- **Karta łącza**: częstotliwość pakietów (50 / 150 / 250 / 333 / 500 Hz, F500 / F1000), modulacja (LoRa ze
  współczynnikiem rozpraszania SF i szerokością pasma albo FLRC), czas nadawania pakietu, ile pakietów na sekundę
  słychać, na ilu kanałach, siła sygnału ponad szumem i drugi poziom mocy, gdy słychać zarówno aparaturę, jak
  i telemetrię odbiornika.
- **Auto gain** (domyślnie włączone) zmniejsza wzmocnienie, gdy pobliska aparatura przesterowuje kartę.
- **Capture 0.5 s** pobiera surowe próbki I/Q (`.cs16`, int16 I,Q, oraz plik `.json`) do analizy offline.

Jak wykrywa łącze (`elrs/elrs_detect.h`):

1. Krótkie FFT (12,8 µs) znajdują wąskie impulsy energii i śledzą każdy przez cały czas jego trwania.
2. Częstotliwość pakietu **LoRa** rośnie równomiernie i „zawija się” raz na symbol (tzw. chirp). Nachylenie i czas
   symbolu dają szerokość pasma i **współczynnik rozpraszania (SF)**.
3. ELRS **skacze** po ~80 kanałach, ale nadaje w **stałym rytmie czasowym**. Momenty startu pakietów, które słyszy
   okno, układają się na okresie pakietów. Bluetooth i Wi-Fi tak się nie układają, więc to je odróżnia.

**Stan obecny: wykrywanie jest przerywane.** W symulacji rozpoznaje wszystkie tryby ELRS 2,4 GHz (30 przypadków
testowych, w tym słabe łącze i aparatura 60 dB ponad szumem). W pierwszym prawdziwym teście z T3U Plus łącze było
widoczne tylko chwilami, a przyczyna jest jeszcze badana. Znane ograniczenia:

- Jedno okno 20 MS/s obejmuje około **jednej czwartej** z 80 MHz pasma ELRS, więc słychać mniej więcej 1 pakiet
  na 4. To wystarcza do rozpoznania łącza, ale nie do śledzenia każdego pakietu. Do śledzenia wszystkich pakietów
  potrzebny jest odbiornik obejmujący całe pasmo naraz.
- **Treść pakietów nie jest dekodowana** (drążki, przełączniki, telemetria). Wymagałoby to demodulacji LoRa/FLRC
  oraz **binding phrase** łącza, żeby odtworzyć sekwencję skoków. Przycisk Capture służy do rozwijania tego na
  nagraniach własnego łącza.
- Poziomy są względne: układ nie ma skalibrowanego pomiaru mocy.
- ELRS 900 MHz jest poza zasięgiem: karta obejmuje tylko 2,4 i 5 GHz.

Zgłaszając problem, dołącz szare linie statusu z ekranu ELRS (DSP %, dropped, restarts, gain), a jeśli możesz, także
nagranie (Capture) zrobione przy włączonym nadajniku.

---

## Aplikacja na Androida

Oryginalny fpvDROID działa na telefonach z Androidem 10+ i USB 3 (Pixel 6 i nowsze działają dobrze). Pokazuje obraz
analogowy i **HDZero** przy 40 MS/s, ale nie ma monitora ELRS. Instalacja oficjalnego wydania:

```sh
brew install --cask android-platform-tools       # adb
# na telefonie: Ustawienia → Informacje o telefonie → 7× stuknij „Numer kompilacji”,
# potem Opcje programisty → Debugowanie USB
adb install -r fpvdroid.apk                        # z github.com/Auburn/fpvDROID/releases/latest
```

Podłącz kartę do telefonu przez przejściówkę USB 3 OTG, otwórz fpvDROID i zezwól mu na użycie karty.

---

## Struktura projektu i budowanie

| Ścieżka | Co to jest |
|---|---|
| `Dockerfile` | Etap 1: Emscripten 4.0.12 (wersja przypięta przez fpvDROID). Pobiera fpvDROID w ustalonym commicie z submodułami, nakłada `patches/`, dodaje `elrs/` i `web-overlay/`, uruchamia `scripts/build-web.sh` z fpvDROID. Etap 2: Node 22 Alpine serwujący stronę. |
| `docker/serve.mjs` | Serwer statyczny z nagłówkami COOP/COEP, których potrzebują wątki WebAssembly, oraz `/healthz`. |
| `docker-compose.yml`, `start-macos.sh` | Jedna usługa na `127.0.0.1:8080`; skrypt, który buduje, uruchamia i otwiera Chrome. |
| `patches/web-0001-rtl8812au-notice.patch` | Wyjaśnia posiadaczom RTL8812AU (AWUS036ACH), dlaczego ich karta nie zadziała. |
| `patches/web-0002-elrs-monitor.patch` | Wpina monitor ELRS w budowanie webowe fpvDROID: komendy, aktualizacje 10 razy na sekundę, przekazywanie nagrań, znaczniki ekranu, punkty zaczepienia w `app.js`. |
| `elrs/elrs_detect.*` | Detektor ELRS (samo DSP, bez sprzętu). |
| `elrs/elrs_monitor.*` | Monitor 2,4 GHz wokół `Receiver` z wifi-sdr: przegląd pasma, okno, automatyczne wzmocnienie, nagrywanie. |
| `elrs/tests/elrs_sim_test.cpp` | Test symulacyjny: skaczące ELRS (LoRa SF5–SF8, FLRC), Bluetooth, Wi-Fi, szum. |
| `web-overlay/site/elrs.js`, `elrs.css` | Ekran ELRS. |

Budowanie innego commita fpvDROID: `docker compose build --build-arg FPVDROID_REF=<commit>` (łatki mogą wtedy
wymagać poprawek). Testy ELRS na Macu, bez sprzętu:

```sh
c++ -std=c++20 -O2 -Ielrs elrs/tests/elrs_sim_test.cpp elrs/elrs_detect.cpp -o /tmp/elrs_sim_test && /tmp/elrs_sim_test
```

---

## Uwagi prawne

- Odbiór analogowego FPV to codzienność widzów, organizatorów zawodów i znajomych pilotów. Dokładnie do tego
  powstał fpvDROID. Oglądaj **własne** drony albo cudze **za zgodą** ich właścicieli (np. na zawodach).
- Nagrywanie, udostępnianie lub wykorzystywanie cudzej transmisji bez zgody może być niezgodne z prawem.
  W Polsce m.in. art. 267 § 3 Kodeksu karnego dotyczy posługiwania się urządzeniem w celu uzyskania informacji,
  do której nie jest się uprawnionym, a komunikację radiową chroni tajemnica komunikacji. Inne kraje mają podobne
  przepisy.
- Projekt **tylko odbiera**: układ nie potrafi nadawać dowolnych sygnałów i nic tutaj nie zagłusza, nie przejmuje
  ani nie zakłóca drona czy jego łącza sterowania.

---

## Autorzy i licencja

- [fpvDROID](https://github.com/Auburn/fpvDROID) (Auburn): odbiornik, dekoder i wersja webowa, na których bazuje
  ten projekt.
- [kepyur](https://github.com/gilankpam/kepyur): aplikacja, z której wywodzi się fpvDROID, oraz jej dekoder HDZero.
- [wifi-sdr](https://github.com/snokvist/wifi-sdr) i [devourer](https://github.com/OpenIPC/devourer): surowe I/Q
  z kart Realtek.
- [Play RX](https://github.com/scerstt/PlayRX), [FPVDesktopWiFiReceiver](https://github.com/Pwn3dP4nd4/FPVDesktopWiFiReceiver):
  pomysły i elementy użyte w fpvDROID.
- [ExpressLRS](https://github.com/ExpressLRS/ExpressLRS): łącze sterowania, którego szuka monitor ELRS (projekt
  niepowiązany).

Licencja: **GPL-2.0**, tak jak fpvDROID i wifi-sdr (GPL-2.0-only).
