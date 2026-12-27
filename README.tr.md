<div align="center">

# Quarry

**C++23 ile sıfırdan yazılmış, sütun tabanlı bir SQL motoru ve tarayıcıda çalışan stüdyosu. Planın neden seçildiğini, tahminin nerede yanıldığını ve sürenin hangi adımda geçtiğini gösterir.**

[English](README.md) | Türkçe

[![CI](https://github.com/ayberkaarda/quarry/actions/workflows/ci.yml/badge.svg)](https://github.com/ayberkaarda/quarry/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/ayberkaarda/quarry)](https://github.com/ayberkaarda/quarry/releases/latest)
[![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

**[Stüdyoyu aç](https://ayberkaarda.github.io/quarry/)**: tarayıcınızda çalışır, yazdığınız ve yüklediğiniz hiçbir şey dışarı çıkmaz.

<img src="docs/screenshots/tr/01-studio.png" alt="Dört tablo üzerindeki bir sorgudan sonra Quarry Stüdyo: plan, yükseklikleri süreyi gösteren siyah çubuklar ve genişlikleri satır sayısını gösteren şeritlerle çizilmiş. En yavaş adım tracks birleşimi; 7.228 satır beklenmiş, 132.853 satır gelmiş, bu yüzden üstündeki şeritler turuncu" width="900">

</div>

> **Sürüm 1.0.0.** Motor, komut satırı ve stüdyo, aşağıdaki kapsam içinde tamamlandı. Bu proje öğrenmek içindir, DuckDB'nin yerini tutmaz; DuckDB burada ölçülen her sorguda daha hızlıdır. İki hedefe ulaşılamadı: bir sorgunun 8 iş parçacığıyla hızlanması ve dosyalara yazılırken çabuk iptal. Stüdyo gerçek bir telefonda, ekran okuyucuyla ve yavaş bir dizüstünde denenmedi. Bkz. [Bilinen sınırlar](#bilinen-sınırlar).

**Öne çıkanlar:**

- **Plan, resmin kendisidir.** Yükseklik süre, genişlik satır sayısıdır. Gri satırlar bekleniyordu, turuncular beklenmiyordu; içlerindeki siyah çekirdek motorun kaç satır beklediğini gösterir. Yanlış tahminin ayrıca bir şekli ve sayısı vardır, yani hiçbir bilgi yalnızca renge bağlı değildir.
- **Kaybeden sıralar.** İyileştirici, her sorguda seçmediği birleşim sıralarını maliyetleri ve nedenleriyle saklar. Birini dayatın, ölçülen süresi seçilenin yanına gelsin ([iyileştirici](docs/internals/optimiser.md)).
- **İkinci bir motorla denetlenir.** TPC-H'den türetilen 22 sorgu ve rastgele yazılan sorgular; bir ve birden çok iş parçacığıyla, birkaç satırlık vektörlerle ve neredeyse hiç bellek olmadan DuckDB ile karşılaştırılır. 68.040 rastgele sorguluk bir saatte hata çıkmadı; daha önceki çalışmaların bulduğu iki hata düzeltildi ([bütün sonuçlar](docs/benchmarks/fuzzing.md)). [Bilerek farklı olan yerler](docs/sql/README.md#different-from-duckdb-on-purpose) listelidir. DuckDB yalnızca denetler, kodu kullanılmaz ([ADR-0004](docs/adr/0004-duckdb-as-the-oracle.md)).
- **Tek motor, iki yer.** Aynı C++ kodu yerelde bütün çekirdeklerde, tarayıcıda ise 0,83 MB'lık WebAssembly olarak çalışır. Tek bağımlılığı standart kütüphanedir ([ADR-0005](docs/adr/0005-one-engine-for-both.md)).
- **Tutulan bir bellek sınırı.** `--memory 16MB`, 1 ölçeğindeki en büyük iki sorguyu yine bitirir: birleşim, gruplama ve sıralama adımları satırlarının bir bölümünü geçici dosyalara yazar ([yürütme](docs/internals/execution.md#memory)).
- **Her seferinde aynı yanıt.** İş parçacığı sayısı, bellek ya da vektör boyutu sonucu da satırların sırasını da değiştirmez; yalnızca `DOUBLE` toplamlarının son basamakları farklı olabilir ([ADR-0007](docs/adr/0007-morsels-and-order.md)).
- **Kayıplar da yayımlanır.** Her sorgunun süresi DuckDB'nin süresinin yanındadır, tutmayanlar da [tabloda](#ölçümler) durur.

## Demo

<img src="docs/screenshots/demo.png" alt="Stüdyonun kaydı: bir sorgu çalışıyor ve en yavaş adımı bir birleşim olan planı beliriyor; Neden bu plan görünümü altı birleşim sırasıyla açılıyor; kaybeden biri dayatılıyor ve iki kat sürüyor; Aşamalar görünümü üç koşulun taramalara nasıl taşındığını gösteriyor" width="900">

Derlenmiş stüdyodan, penceresiz bir tarayıcıda çekildi. Fare işaretçisi görüntülere sonradan çizildi; kareler, yanıtların sürdüğünden daha uzun durur. Kayıt İngilizcedir.

## Özellikler

- **SQL.** Her türden birleşim, gruplama, `HAVING`, `DISTINCT`, `WITH`, `UNION ALL`, `ORDER BY`, `LIMIT`, `OFFSET` ve birleşime dönüşen bağıntılı alt sorgular ([tam liste](docs/sql/README.md)).
- **Türler.** 32 ve 64 bitlik tam sayılar, 38 basamağa kadar kesin ondalıklar, `DOUBLE`, tarih, zaman damgası, UTF-8 metin ve `NULL`.
- **Maliyete dayalı iyileştirici.** Her sütunun istatistikleri, beş tür yeniden yazma kuralı ve 12 tabloya kadar bütün dallı birleşim sıraları üzerinde dinamik programlama.
- **Vektörel ve paralel yürütme.** Bir seferde 2.048 satıra kadar. İşçiler tablonun küçük parçalarını alır, hızlı olan daha çok parça alır.
- **Her veritabanı tek dosya.** Sütunlar sözlükle, tekrar uzunluklarıyla ya da sayı başına birkaç bitle saklanır; her parçanın bir sağlama toplamı vardır. Eşleşen satırı olamayacak parçalar atlanır.
- **CSV dosyaları.** Türler ilk kayıtlardan bulunur. Uymayan her satır, satır numarası ve nedeniyle söylenir; hiçbiri sessizce atlanmaz.
- **Yardımcı olan hatalar.** Her hata sorgudaki yerini gösterir, yanlış bir ad en yakın doğru adla birlikte gelir.
- **Stüdyo.** Düzenleyici, plan, birleşim sıraları, metinden plana kadar bütün aşamalar ve işçilerin zaman çizgisi. Komut satırının yazdığı planları açar, ilk ziyaretten sonra çevrimdışı çalışır.
- **Türkçe ve İngilizce**, ikisi de eksiksiz; klavye ve fareyle kullanılır, tarayıcı testlerinde axe ile denetlenir.

Bu sürümde olmayanlar: işlemler (transaction), `UPDATE` ve `DELETE`, indeksler, pencere fonksiyonları, sunucu, kullanıcılar ve yetkiler, Parquet ve birden çok bilgisayarda yürütme.

## Mimari

```mermaid
flowchart LR
  subgraph Front["Metinden plana"]
    SQL["Sözcük ve sözdizimi çözümü<br/>engine/sql"]
    BIND["Adlar, türler, alt sorgular<br/>engine/bind"]
    OPT["Kurallar, tahminler, birleşim sıraları<br/>engine/opt"]
  end
  EXEC["İş hatları ve işçiler<br/>engine/exec"]
  STORE[("Tablolar, istatistikler, .qry dosyası<br/>engine/storage")]
  API["Veritabanı, JSON olarak plan<br/>engine/api"]
  CLI["Komut satırı<br/>cli"]
  WASM["WebAssembly<br/>wasm"]
  STUDIO["Tarayıcıdaki stüdyo<br/>studio"]

  CLI --> API
  STUDIO <-- "worker, JSON" --> WASM
  WASM --> API
  API --> SQL --> BIND --> OPT --> EXEC
  STORE -- "istatistikler" --> OPT
  STORE <-- "sütunlar" --> EXEC
  API -. "plan, kararlar, süreler" .-> STUDIO
```

Bağımlılıklar yalnızca aşağıya bakar; biri bakmazsa CI'daki bir betik hata verir.

**Bir sorgunun başından geçenler**

```mermaid
sequenceDiagram
  participant S as Stüdyo
  participant E as Motor
  participant O as İyileştirici
  participant W as İşçiler
  S->>E: sorgunun metni
  E->>O: adları ve türleri belli plan
  O->>O: yeniden yaz, tahmin et, sıraları karşılaştır
  O-->>E: en ucuz plan ve kaybedenlerin günlüğü
  loop her iş hattı için
    E->>W: tablonun parçaları
    W-->>E: satırlar, süreler, bellek
  end
  E-->>S: satırlar, tahminleri ve ölçümleriyle plan
  S->>E: aynı sorgu, kaybeden bir sırayla
  E-->>S: ölçülen süresi
```

Plan, [şeması](schema/plan.schema.json) olan bir JSON belgesi olarak taşınır; stüdyonun türleri bu şemadan üretilir. Parçaların nasıl çalıştığı [docs/internals](docs/internals/README.md) altında anlatılır (İngilizce).

## Ekran görüntüleri

Derlenmiş stüdyodan, radyo istasyonları hakkındaki uydurma örnek veriyle çekildi. Görüntüleri çeken betik: [studio/scripts/pictures.ts](studio/scripts/pictures.ts).

### Neden bu plan?

Altı birleşim sırasının hepsi, öngörülen maliyetleriyle. En pahalısı dayatıldı: planının ortasından daha çok satır geçtiği için iki kat sürüyor.

![Seçilen ve dayatılan plan yan yana, yanlarında altı birleşim sırasının tablosu](docs/screenshots/tr/02-why.png)

### Aşamalar

Metinden sözdizimi ağacına, kurallara ve çalışan plana satır satır. Burada üç koşul taramalara taşınıyor.

![Sorgunun metninden fiziksel plana beş sütun; üç koşuldan taşındıkları taramalara giden oklar](docs/screenshots/tr/03-stages.png)

### Zaman çizgisi

Komut satırından gelen sekiz işçili bir plan, altında tarayıcıdaki tek işçili çalışma.

![Her işçinin aldığı tablo parçalarını gösteren sekiz şerit ve tarayıcı için bir şerit](docs/screenshots/tr/04-timeline.png)

### Büyük planlar

Çok adımlı planlar kaydırılabilir, yakınlaştırılabilir ve katlanabilir.

![Beş eş dalı olan bir plan; her dalda en yavaş adım aynı birleşim](docs/screenshots/tr/05-large.png)

### Az bellek

1 MB sınırıyla yerel bir çalışma. Plan, bir birleşimin hangi parçalarının diske gittiğini gösterir.

![Bir birleşimin on altı parçası, dokuzu diske yazılmış, bellek sınırın altında](docs/screenshots/tr/06-memory.png)

### CSV dosyası yükleme

Uymayan satırlara ne olacağına siz karar vermeden hiçbir şey yüklenmez.

![CSV dosyasının uymayan dört satırı; her birinin satır numarası, nedeni ve beklenen türü](docs/screenshots/tr/07-csv.png)

### Hatalar

![instrment adlı bir sütun olmadığını söyleyen ileti, sorgudaki yeri ve instrument adını kullanan düğme](docs/screenshots/tr/08-error.png)

### Küçük ekranda

<p>
<img src="docs/screenshots/tr/09-phone-studio.png" alt="Telefon genişliğinde stüdyo: sorgu ve sonuç" width="270">
<img src="docs/screenshots/tr/10-phone-why.png" alt="Telefon genişliğinde Neden bu plan görünümü: birleşim sıraları" width="270">
<img src="docs/screenshots/tr/11-phone-timeline.png" alt="Telefon genişliğinde zaman çizgisi" width="270">
</p>

## Komut satırı

Gerçek bir oturum. Program `-c` verilmezse bir kabuk olarak açılır; bir dosya adı verilirse tablolar o dosyada saklanır. Komut satırı İngilizcedir.

```console
$ quarry music.qry load requests.csv --type asked_on=DATE
separator: ,
first line: names
types from the first 4 records

column      type
----------  -------
request_id  INTEGER
asked_on    DATE
rating      VARCHAR

line 3, column asked_on: December has 31 days, expected DATE (the value is '2026-12-32')
conversion error: 1 of 4 rows do not fit, and nothing was loaded
hint: change a type with --type column=TYPE, or leave these rows out with --skip-bad

$ quarry --sample -c "SELECT s.region, count(*) AS plays, round(avg(p.seconds), 1) AS seconds
    FROM plays p JOIN stations s ON s.station_id = p.station_id
    WHERE s.region <> 'Coast' GROUP BY s.region ORDER BY plays DESC LIMIT 3"
region    plays  seconds
-------  ------  -------
Hills    120325    221.2
Valley   120067    221.4
Islands  120037    221.6
(3 rows)

$ quarry --sample -c "EXPLAIN SELECT k.instrument, count(*) AS plays FROM plays p
    JOIN tracks t ON t.track_id = p.track_id JOIN credits k ON k.track_id = t.track_id
    WHERE t.release_year = 2026 GROUP BY k.instrument ORDER BY plays DESC LIMIT 3"
plan                                                        estimated_rows
----------------------------------------------------------  --------------
limit 3                                                                  3
  sort by plays DESC, top 3                                              3
    project instrument, plays                                           14
      aggregate count(*) AS plays by instrument                         14
        inner join on track_id = t.track_id                          52663
          scan plays AS p: track_id                                 600000
          inner join on k.track_id = t.track_id                       2633
            scan credits AS k: k.track_id, instrument               120265
            project t.track_id                                         665
              filter release_year = 2026                               665
                scan tracks AS t: t.track_id, release_year           30000
(11 rows)
```

`EXPLAIN ANALYZE` sorguyu çalıştırır ve her adımın satırlarını, süresini, işçilerini, belleğini ve atlanan parçalarını ekler. `EXPLAIN (ORDERS)`, birleşim sıralarını kaybetme nedenleriyle listeler. `EXPLAIN (ANALYZE, FORMAT JSON)`, stüdyonun açtığı dosyayı yazar.

## Teknolojiler

| Bileşen | Yol | Kullanılanlar |
|---|---|---|
| Motor | [`engine`](engine) | C++23, yalnızca standart kütüphane |
| Komut satırı | [`cli`](cli) | CLI11 |
| Tarayıcı derlemesi | [`wasm`](wasm) | Emscripten |
| Stüdyo | [`studio`](studio) | TypeScript, React, Vite, Tailwind CSS, CodeMirror; plan SVG olarak çizilir |
| Testler | [`tests`](tests), [`studio/e2e`](studio/e2e) | Catch2, libFuzzer, sanitizer'lar, DuckDB ile pytest, Vitest, Playwright, axe |
| Derleme | [`scripts`](scripts), [`justfile`](justfile) | CMake, Ninja, vcpkg, just; Windows'ta MSVC, Linux'ta Clang |

Bütün sürümler sabittir ve [docs/versions.md](docs/versions.md) dosyasında listelenir.

## Hızlı başlangıç

**Bakın.** [Stüdyoyu açın](https://ayberkaarda.github.io/quarry/) ve *Çalıştır* düğmesine basın.

**Kullanın.** Komut satırını [sürümler sayfasından](https://github.com/ayberkaarda/quarry/releases/latest) indirin. x86-64 işlemcide Windows 10 ve sonrasında, Linux'ta ise glibc 2.38 ve sonrası ile `libgcc_s` varsa (örneğin Ubuntu 24.04) çalışır. Dosyalar imzalı değildir; sağlama toplamları `SHA256SUMS` dosyasındadır. Stüdyonun tablolarıyla başlayın:

```sh
quarry --sample
```

**Derleyin.** Gerekenler: Python 3.12 ya da yenisi, Node.js 26.15.1, pnpm 12.30.1, [just](https://just.systems); Windows'ta C++ araçlarıyla Visual Studio 2022, Linux'ta libc++ ile Clang 23. Geri kalan her şeyi `just setup`, `tools/` klasörüne indirir.

```sh
git clone https://github.com/ayberkaarda/quarry.git
cd quarry
just setup
just engine                      # motoru ve komut satırını derle ve test et
just browser                     # motoru tarayıcı için derle ve test et
pnpm --dir studio engine         # onu stüdyoya kopyala
pnpm --dir studio dev            # stüdyoyu bilgisayarınızda başlat
```

## Ölçümler

AMD Ryzen 5 7600, 6 çekirdek ve 12 iş parçacığı, 31 GB, Windows 11. Sıcak önbellekle en az beş çalışmanın ortancası. Sorgular ve tablolar 1 ölçeğindeki TPC-H'den türetildi; bunlar resmî sonuç değildir.

| Hedef | İstenen | Ölçülen |
|---|---|---|
| Doğru sonuç | DuckDB ile 22'de 22 | 0,01, 0,1 ve 1 ölçeklerinde 22'de 22 |
| DuckDB 2.0.1 ile süre oranı, geometrik ortalama, 8 iş parçacığı | en çok 5 kat | 2,97 kat |
| 8 iş parçacığıyla hızlanma, tarama ve toplama | en az 5 kat | Q1: 5,56 kat, **Q6: 4,22 kat, tutmadı** |
| 256 MB bellekle Q9 ve Q18 | bitmeleri | 117,1 ve 98,9 ms |
| 8 iş parçacığıyla CSV yükleme | en az 200 MB/sn | 428 MB/sn |
| Tarayıcı için motor, sıkıştırılmış | en çok 3 MB | 0,83 MB |
| Motor yüklendikten sonra tarayıcıda ilk sonuç | en çok 1 sn | Bu bilgisayarda 0,14 sn; dizüstünde denenmedi |
| Stüdyoda büyük plan | saniyede 60 kare | 92 adımla 60 |
| İptal | en çok 100 ms | Tarayıcıda 3 – 26 ms, yerelde dosyasız en çok 32 ms; **dosyalara yazılırken tutmuyor** |

DuckDB 22 sorgunun hepsinde daha hızlı. 8 iş parçacığıyla en az 1,28 (Q22), en çok 8,16 kat (Q17).

<details>
<summary>Bütün sorgular, milisaniye</summary>

| Sorgu | Quarry, 8 iş parçacığı | DuckDB, 8 iş parçacığı | Oran | Quarry, 1 iş parçacığı | DuckDB, 1 iş parçacığı | Oran |
|---|---:|---:|---:|---:|---:|---:|
| Q01 | 109,4 | 20,9 | 5,24 | 607,9 | 85,5 | 7,11 |
| Q02 | 27,6 | 8,0 | 3,44 | 67,3 | 9,8 | 6,83 |
| Q03 | 47,2 | 15,7 | 3,00 | 193,5 | 45,4 | 4,26 |
| Q04 | 59,4 | 13,0 | 4,58 | 184,6 | 38,8 | 4,75 |
| Q05 | 57,3 | 17,2 | 3,33 | 215,7 | 53,2 | 4,05 |
| Q06 | 20,1 | 7,4 | 2,74 | 85,0 | 28,3 | 3,00 |
| Q07 | 45,9 | 16,7 | 2,75 | 192,0 | 50,6 | 3,80 |
| Q08 | 49,5 | 16,8 | 2,94 | 207,8 | 47,7 | 4,35 |
| Q09 | 101,3 | 44,7 | 2,26 | 356,0 | 145,5 | 2,45 |
| Q10 | 66,1 | 37,4 | 1,76 | 196,2 | 91,3 | 2,15 |
| Q11 | 17,0 | 7,0 | 2,42 | 40,9 | 15,0 | 2,73 |
| Q12 | 32,5 | 15,5 | 2,09 | 138,0 | 55,5 | 2,48 |
| Q13 | 93,3 | 44,1 | 2,11 | 398,9 | 137,9 | 2,89 |
| Q14 | 21,6 | 13,5 | 1,60 | 89,4 | 34,6 | 2,58 |
| Q15 | 52,0 | 9,3 | 5,56 | 172,8 | 31,4 | 5,50 |
| Q16 | 35,8 | 23,0 | 1,56 | 71,3 | 36,8 | 1,94 |
| Q17 | 116,4 | 14,3 | 8,16 | 262,5 | 51,3 | 5,12 |
| Q18 | 99,9 | 31,0 | 3,23 | 335,9 | 157,1 | 2,14 |
| Q19 | 43,8 | 17,8 | 2,46 | 159,2 | 46,6 | 3,42 |
| Q20 | 66,7 | 17,4 | 3,83 | 190,4 | 51,3 | 3,71 |
| Q21 | 208,6 | 29,2 | 7,14 | 640,4 | 107,8 | 5,94 |
| Q22 | 24,8 | 19,3 | 1,28 | 53,3 | 26,9 | 1,98 |

</details>

Birleşim sırası aramak işe yarıyor: 22 sorgu, metinlerindeki sırayla aldıkları sürenin 0,60 katı kadar sürüyor (geometrik ortalama, 1 ölçeği, tek iş parçacığı). Hiçbiri %5'ten çok yavaşlamadı. Dağılımlar, 2'den 12'ye kadar iş parçacığıyla hızlanma, tahmin hataları ve yöntem [docs/benchmarks](docs/benchmarks/README.md) altında.

## Testleri çalıştırma

```sh
just check      # bu sistemin çalıştırabildiği her şey
just engine     # birim testleri, SQL dosyaları ve komut satırı
just browser    # aynı birim testleri WebAssembly olarak
just oracle     # DuckDB ile karşılaştırma: 22 sorgu, rastgele sorgular, az bellek
just studio     # stüdyonun türleri, lint ve birim testleri
just e2e        # gerçek motorla, gerçek bir tarayıcıda stüdyo, penceresiz
just sanitizers # adres, tanımsız davranış ve iş parçacıkları, Linux'ta
```

İlk `just oracle`, DuckDB'nin veri üreticisini indirir. Sonrasında testler ağa gerek duymaz. 4183 numaralı kapı doluysa `just e2e` için `QUARRY_PORT` değişkenini verin.

## CI

- **windows, linux:** uyarıları hata sayan derleme, birim testleri, SQL dosyaları, komut satırı; Linux'ta ayrıca biçim, statik çözümleme, bağımlılık yönü ve DuckDB ile karşılaştırma.
- **sanitizers:** bütün testler adres ve tanımsız davranış denetimiyle ve thread sanitizer ile; SQL, CSV ve veritabanı dosyaları için iki dakika fuzzing.
- **browser:** WebAssembly olarak motor, stüdyonun denetimleri ve axe ile tarayıcı testleri.
- **supply-chain:** bütün geçmişte sızmış anahtar taraması, bilinen açıklar, riskli ayarlar.
- **pages:** ana daldaki stüdyoyu GitHub Pages'e koyar.
- **release:** sürüm etiketi için her şeyi yeniden derler, Linux programını hiçbir şey kurulu olmayan sistemlerde dener ve bir insanın yayımlayacağı bir taslak hazırlar.

## Güvenlik notları

- **Sorgulara, CSV, veritabanı ve plan dosyalarına güvenilmez.** Boyutları ve derinlikleri sınırlıdır. İlk üçü her pull request'te adres ve tanımsız davranış denetimiyle fuzzing'den geçer.
- **Sayfadan dışarı hiçbir şey çıkmaz.** İçerik güvenlik politikası başka hiçbir kaynağa izin vermez; bir istek dışarı giderse bütün tarayıcı testleri hata verir.
- **Metin hiçbir zaman işaretleme sayılmaz.** Testler sorgulara, dosyalara ve izlere HTML koyar ve sayfada arar.
- **Geçici dosyalar** özel bir klasöre yazılır; kapandıklarında, çökmeden sonra da, işletim sistemi onları siler ([ADR-0008](docs/adr/0008-memory-and-files.md)).
- **Hiçbir dosya yarım yazılmaz.** Yeni dosya en sonda eskisinin yerine geçer, hasar sağlama toplamlarıyla bulunur ([dosya biçimi](docs/internals/file-format.md)).

## Proje durumu

| Aşama | Kapsam | Durum |
|---|---|---|
| 0 | Üç hedef için derleme, CI, kararlar | Tamam |
| 1 | Sözdizimi, bağlama, tarama, süzme, basit toplamlar, CSV, komut satırı | Tamam |
| 2 | Birleşimler, gruplama, sıralama, alt sorgular | Tamam |
| 3 | Dosya biçimi, kodlamalar, bölge haritaları, istatistikler | Tamam |
| 4 | Kararlarının günlüğünü tutan iyileştirici | Tamam |
| 5 | İş parçacıkları, bellek sınırı, diske taşma | Tamam |
| 6 | Tarayıcıdaki stüdyo | Tamam |
| 7 | Fuzzing, DuckDB ile ölçümler, belgeler, sürüm | Tamam |

### Bilinen sınırlar

- **SQL standardının bir bölümü.** Pencere fonksiyonları, `ALL` olmadan `UNION`, `NATURAL` ve `LATERAL` birleşimler, özyinelemeli `WITH`, `ANY` ve `ALL` yoktur. Birleşime dönüşemeyen alt sorgular, yerleri gösterilerek reddedilir ([liste](docs/sql/README.md)).
- **Tablolar bütün olarak yazılır.** `INSERT`, `UPDATE` ve `DELETE` yoktur, her değişiklik dosyanın tamamını yeniden yazar. Motor, bir kez yükleyip çok kez sormak içindir.
- **Aynı anda tek program.** İşlemler (transaction) yoktur; iki program aynı dosyaya yazmamalıdır.
- **İptal diski bekleyebilir.** Dosyalar olmadan 100 ms'den kısa sürer. Çok geride kalmış bir diske geçici dosya yazan bir sorguda iki saniyeyi buldu ([yürütme](docs/internals/execution.md#cancel)).
- **Tarayıcı tek iş parçacığı kullanır.** Orada iş parçacıkları, durağan bir sunucunun gönderemediği başlıklar ister. Tarayıcıda ayrıca en çok 2 GB bellek vardır ve geçici dosya yazılmaz.
- **Tahminler, birbirine bağlı sütunları bilmez.** Stüdyonun ilk sorgusu bunu bilerek gösterir: yeni parçalar, istatistiklerin söyleyebileceğinden daha sık çalınır.
- **Metinler yalnızca tekrar ediyorsa küçülür.** Test verisinde saklanan baytların dörtte üçü, hiçbir kodlamanın küçültemediği metinlerdir ([saklama](docs/benchmarks/storage.md)).
- **Denenmeyenler:** gerçek bir telefon, ekran okuyucu, test bilgisayarından yavaş bir dizüstü, macOS ve x86-64 dışındaki işlemciler. Motor Firefox ve WebKit'te de denendi, stüdyo yalnızca Chromium'da.

## Proje yapısı

```text
quarry/
├── engine/        Motor: sql, bind, opt, exec, storage, api
├── cli/           `quarry` programı
├── wasm/          Tarayıcı derlemesinin dışarı verdikleri
├── schema/        JSON olarak plan
├── studio/        Stüdyo, tarayıcı testleri ve görüntüleri çeken betik
├── tests/
│   ├── unit/      Bütün hedeflerde C++ testleri
│   ├── sql/       Sonuçlarıyla sorgular
│   ├── cli/       Komut satırı
│   ├── fuzz/      Fuzzing hedefleri
│   └── oracle/    DuckDB ile karşılaştırma
├── bench/         docs/benchmarks dosyalarını yazanlar
├── scripts/       Araçlar, derlemeler, bağımlılık yönü denetimi
└── docs/          SQL, iç yapı, kararlar, ölçümler
```

## Belgeler

Belgeler İngilizcedir.

| Belge | İçerik |
|---|---|
| [docs/sql](docs/sql/README.md) | Çalışan SQL, sınırları ve DuckDB'den bilerek ayrılan yerler |
| [docs/internals](docs/internals/README.md) | Sorgu metninden satırlara giden yol, kodun içinde bir rehber |
| [docs/internals/optimiser.md](docs/internals/optimiser.md) | Kurallar, tahminler, maliyetler ve birleşim sırası araması |
| [docs/internals/statistics.md](docs/internals/statistics.md) | Bir sütun hakkında ne biliniyor ve nasıl |
| [docs/internals/execution.md](docs/internals/execution.md) | İş hatları, işçiler, bellek ve geçici dosyalar |
| [docs/internals/file-format.md](docs/internals/file-format.md) | Bayt bayt `.qry` dosyası |
| [docs/internals/browser.md](docs/internals/browser.md) | Tarayıcıdaki motor ve orada bir sorgunun iptali |
| [docs/benchmarks](docs/benchmarks/README.md) | Bütün hedefler ve ölçülen değerleri, [DuckDB karşısında](docs/benchmarks/execution.md), [iyileştirici](docs/benchmarks/optimiser.md), [saklama](docs/benchmarks/storage.md), [rastgele sorgular ve baytlar](docs/benchmarks/fuzzing.md) |
| [docs/adr](docs/adr) | Kararlar: [0001](docs/adr/0001-cpp23-without-dependencies.md) bağımlılıksız C++23, [0002](docs/adr/0002-vectorised-push-pipelines.md) iş hatlarında vektörler, [0003](docs/adr/0003-own-file-format.md) kendi dosya biçimi, [0004](docs/adr/0004-duckdb-as-the-oracle.md) denetçi olarak DuckDB, [0005](docs/adr/0005-one-engine-for-both.md) ikisi için tek motor, [0006](docs/adr/0006-layout-of-the-file.md) dosyanın düzeni, [0007](docs/adr/0007-morsels-and-order.md) lokmalar ve sıra, [0008](docs/adr/0008-memory-and-files.md) bellek ve dosyalar, [0009](docs/adr/0009-cancel-in-the-browser.md) tarayıcıda iptal |
| [docs/DECISIONS.md](docs/DECISIONS.md), [docs/BACKLOG.md](docs/BACKLOG.md) | Küçük kararlar ve kapsam dışındaki fikirler |
| [CHANGELOG.md](CHANGELOG.md) | Her sürümde gelenler |

## Lisans

Apache-2.0, bkz. [LICENSE](LICENSE). İndirilen dosyalardaki başkalarına ait yazılımlar [THIRD-PARTY.md](THIRD-PARTY.md) dosyasında, stüdyodakiler *Lisanslar* bağlantısında listelenir.
