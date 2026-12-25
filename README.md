# SON YÖRÜNGE / LAST ORBIT

15 saniyelik kısa animasyon film — **tek dosya C++** (`film.cpp`, 1069 satır), üçüncü taraf kütüphane yok.
Ray-marched signed-distance-field renderer, prosedürel karakter ve arazi, prosedürel tipografi,
kendi PNG yazarı, ham RGB pipe çıkışı. Ses yok (sessiz film).

## Teknik künye

| | |
|---|---|
| Çözünürlük | 960 x 400 (2.40:1) |
| kare hızı | 24 fps sabit |
| Süre | 15.000 s / 360 kare |
| AA + motion blur | piksel başına 4 jitter örnek + 180° deklanşör (hareket bulanıklığı) |
| Renderer | sphere tracing (cisimler) + log-space marching & bisection (heightfield arazi) |
| Gölgeler | soft shadow (18 adım, penumbra integrali), 2 adımlı AO |
| Atmosfer | analitik alacakaranlık saçılması, yıldız alanı, nebula, anamorfik lens streak |
| Grade | ACES tonemap + teal-orange split tone + vignette + film grenli dither |
| Encode | libx264, CRF 20, yuv420p, +faststart |
| Derleyici | MSVC 19.51 (VS BuildTools 18), `/O2 /arch:AVX2 /std:c++17` |
| Render süresi | 883 s (2.28 s/kare, 14 çekirdek, `std::thread` satır havuzu) |

## Sahneler

| # | kare | süre | sahne |
|---|---|---|---|
| 1 | 0–52 | 0.0–2.2 | Geniş plan: kuru ovalarda tek astronaut, ufkun üstünde Dünya. Başlık: **SON YÖRÜNGE / LAST ORBIT** |
| 2 | 53–124 | 2.2–5.2 | Yavaş dollies, omzunun üstünden; altın vizör güneşi yakalar |
| 3 | 125–206 | 5.2–8.6 | Süzülme planı: kamera yüzeyin üstünden geçer, astronaut ufukta kalır |
| 4 | 207–278 | 8.6–11.6 | Yakın plan: eldiven, sırt çantası, anten; el kalkar |
| 5 | 279–321 | 11.6–13.4 | Dünya'ya doğru tilt-up, gezegen kadrajı doldurur |
| 6 | 322–359 | 13.4–15.0 | Siyaha salım, kapanış kartı: **SON / C++ / SDF RAYMARCH** |

## Üret

```bat
build.cmd                       :: cl ile film.exe
render.cmd                      :: 360 kare -> ffmpeg -> ..\film.mp4  (~15 dk)
```

Tek kare / aralık üretmek için:

```bat
film.exe --png probe --from 160 --to 161        :: PNG'ler probe/f0160.png
film.exe --pipe --from 0 --to 360 > raw.rgb     :: ham rgb24 akışı (960*400*3 bayt/kare)
```

`render.cmd` bilinçli olarak **cmd.exe** altında çalışır: PowerShell yerel komutlar arasındaki
pipe'ı metne çevirdiği için ham piksel akışını bozar (480 karelik bozuk mp4 üretti). Doğru boru:

```bat
film.exe --pipe --from 0 --to 360 | ffmpeg -f rawvideo -pix_fmt rgb24 -s 960x400 -r 24 -i ^
  - -c:v libx264 -preset medium -crf 20 -pix_fmt yuv420p -movflags +faststart ..\film.mp4
```

Portable derleme (doğrulanmadı, tek dosya C++17 + `<thread>`):

```sh
g++ -O3 -march=native -std=c++17 -pthread film.cpp -o film
```

## Dosyalar

```
film.cpp      kaynak kodun tamamı
build.cmd     MSVC derleme betiği
render.cmd    render + encode hattı
film.exe      derlenmiş renderer
posters\poster.png   160. kare afişi
..\film.mp4          bitmiş film
..\film_teaser.gif   480 px / 8 fps döngülü tanıtım
```
