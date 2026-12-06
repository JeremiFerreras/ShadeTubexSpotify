# ShadeTube — Spotify Desktop yardımcısı

ShadeTube, **resmî Spotify Desktop uygulamasına** eşlik eden yerel bir masaüstü uygulamasıdır. Hesap oturumundan, ses çözümlemeden, çıkış aygıtından, oynatma kısıtlamalarından ve reklamlardan Spotify sorumludur. ShadeTube müziği video platformlarından veya üçüncü taraf ses sunucularından aktarmaz ya da indirmez.

> **Geliştirme durumu:** deneysel. Spotify Desktop kontrolü ve katalog bağlantısı denetlenmektedir. Bu dalı kararlı bir genel sürüm olarak değerlendirmeyin. Gerçek kod ve test durumu için [Spotify-only durum kaydına](docs/SPOTIFY_ONLY_STATUS.md) bakın.

## Hedeflenen işlevler

- `spotify:track:` URI'siyle bir Spotify parçasını resmî Spotify Desktop uygulamasında açmak.
- Windows System Media Transport Controls üzerinden etkin Spotify medya oturumunu okumak.
- Oynat, duraklat, önceki, sonraki, konum, karıştırma ve tekrar komutlarını oturuma göndermek.
- Çalan parça bilgisini yansıtmak ve Spotify parçalarından oluşan bir ShadeTube sırası yönetmek.
- Uygulama simgesi ve görev çubuğu kimliğini albüm kapağından bağımsız tutmak.

Ses akışını Spotify Desktop çözer; ShadeTube Spotify ses akışını almaz. Spotify Desktop kurulu ve oturum açık olmalıdır. Eksik veya desteklenmeyen Spotify URI'si güvenli biçimde hata verir; başka bir yayın kaynağına geçiş yapılmaz.

## Spotify-only sürümünde bulunmayan işlevler

Spotify Desktop çıkışı yerel dosya çalma, indirme, üçüncü taraf ses akışları, Cast çıkışları, SponsorBlock, müzik videosu, ses kalitesi seçimi, dahili ses DSP'si, crossfade veya AutoMix desteklemez. Bu işlevler Spotify kontrolleri gibi gösterilmemelidir. Süreç bazlı görselleştirici de Windows uyumluluğu ve politika onayı netleşene kadar sürüm kapsamı dışındadır.

ShadeTube Spotify reklamlarını kaldırmaz, Spotify istemcisini yamamaz ve hesap kısıtlamalarını aşmaz. Reklamlar ve oynatma hakları Spotify'a ve kullanıcının abonelik planına bağlıdır.

## Derleme ve geliştirme

Windows CI yapılandırması [`.github/workflows/windows.yml`](.github/workflows/windows.yml) dosyasındadır. Kaynak dalı temizlenmektedir; kullanılabilir sayılmadan önce Windows derlemesinin başarılı olması gerekir.

Uygulama kaydı, test sınırları, platform kısıtları ve kalan sürüm koşulları için [`docs/SPOTIFY_ONLY_STATUS.md`](docs/SPOTIFY_ONLY_STATUS.md) dosyasını okuyun.

## Platform ve politika notu

Spotify Developer Mode hesap ve API uç noktası kısıtlamalarına tabidir. Spotify Developer Policy; Spotify'ın temel deneyimini izinsiz taklit eden, kayıtları görsel medyayla senkronize eden veya Spotify içeriğini başka hizmetlerin akışlarıyla birleştiren uygulamalara da kısıtlamalar getirir. Bu nedenle uygulamanın herkese açık dağıtımı için politika incelemesi ve Spotify'ın istediği yazılı izinler gerekir. Desteklenen bir genel API entegrasyonu iddia edilmeden önce belgelendirilmemiş web-player uç noktalarından geçiş yapılmalıdır.

Resmî kaynaklar:
- [Spotify Developer Policy](https://developer.spotify.com/policy)
- [Spotify Developer Access and Platform Security](https://developer.spotify.com/blog/2026-02-06-update-on-developer-access-and-platform-security)
- [Spotify Web API February 2026 migration guide](https://developer.spotify.com/documentation/web-api/tutorials/february-2026-migration-guide)

ShadeTube bağımsız bir projedir; Spotify ile bağlantılı değildir ve Spotify tarafından onaylanmamıştır.
