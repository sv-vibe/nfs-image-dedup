# nfs-image-dedup

[English](./README.md) · [Русский](./README.ru.md) · **Latviešu**

Meklējiet identiskus attēlus Debian 13.8 (Trixie) sistēmā. Pēc noklusējuma rīks tikai uzrāda sakritības. Ar `--apply` tas izmanto `FICLONE`, lai koplietotu datus, saglabājot failu nosaukumus, inodes un cietās saites. Failus joprojām var rediģēt neatkarīgi.

Būvēšana

C++11 · GNU Make · Linux galvenes

```sh
git clone https://github.com/sv-vibe/nfs-image-dedup.git
cd nfs-image-dedup
make
./build/nfs-image-dedup --help
```

Sējuma pārbaude un skenēšana

Parādiet klonēšanas atbalstu ar `--probe`, kas izveido divus pagaidu failus. Izvēlieties rakstāmu mapi lokālā sējumā ar reflink atbalstu vai NFSv4.2 serverī ar `CLONE` atbalstu. Izmēģinājuma režīmā piekļuves tiesības nemainās.

```sh
./build/nfs-image-dedup --probe /mnt/photos
./build/nfs-image-dedup --dry-run /mnt/photos/2024 /mnt/photos/2025
```

Izmaiņu veikšana

**Pirms šīs komandas apturiet visus rakstīšanas procesus, arī citos NFS klientos.** Salīdzināšana un klonēšana ir atsevišķas darbības. Abiem failiem jābūt lasāmiem un mērķa failam arī rakstāmam. Tā laika zīmogi var mainīties.

```sh
./build/nfs-image-dedup --apply --jobs 16 /mnt/photos/2024 /mnt/photos/2025
```

Ar `--apply` īpašnieka grupa iegūst `g+rw` attēliem (arī unikāliem un tukšiem), `g+rx` mapēm ceļā līdz attēliem atlasītajās mapēs un `g+x` augstākām mapēm līdz failu sistēmas saknei. Izmaiņas attiecas uz visām cietajām saitēm. Ja klonēšana neizdodas, kopijas vai cietās saites netiek veidotas.

Skatiet `nfs-image-dedup.log` vai norādiet `--log-file PATH`. Izejas kods 0 nozīmē sekmīgu izpildi, 1 — apstrādes kļūdu, 2 — nepareizus argumentus. `cloned` rāda darbību skaitu, nevis ietaupītos baitus. Izvēlieties no 1 līdz 128 pavedieniem ar `--jobs`.

## Papildu būvēšanas atkarības atsevišķā Debian 13.8 (Trixie) datorā ar administratora tiesībām

```sh
sudo apt-get update
sudo apt-get install --no-install-recommends g++ make
```
