# Konfigurasi Wi-Fi ESP32

Setelah firmware dipasang, Wi-Fi dapat diganti tanpa upload firmware lagi.

## Konfigurasi pertama

Jika belum ada Wi-Fi tersimpan dan `config.h` masih memakai nilai contoh, ESP32 otomatis membuat hotspot setup. Jika kredensial awal tidak cocok, gunakan prosedur **Mengganti Wi-Fi** di bawah.

## Mengganti Wi-Fi

1. Pastikan mesin berhenti.
2. Tahan tombol fisik **STOP** selama 5 detik.
3. Buka Serial Monitor pada 115200 baud untuk melihat nama dan password hotspot setup yang dibuat perangkat.
4. Sambungkan ponsel atau komputer ke hotspot `BRIKET-SETUP-...`.
5. Buka `http://192.168.4.1`, masukkan SSID dan password Wi-Fi baru, lalu simpan.
6. Setelah ESP32 berhasil terhubung, kredensial disimpan di NVS dan hotspot setup ditutup otomatis.

Jika koneksi gagal, portal tetap aktif agar kredensial dapat dicoba kembali. Wi-Fi lokal hanya disimpan di NVS perangkat, tidak dikirim ke Supabase.

## Perintah START setelah koneksi terputus

Dashboard menonaktifkan START ketika heartbeat ESP32 kedaluwarsa. Firmware juga mengabaikan START yang tertinggal di Supabase setelah koneksi Wi-Fi atau koneksi Supabase pulih. Pastikan indikator ESP32 sudah online, lalu kirim START lagi.

Firmware memverifikasi koneksi Supabase menggunakan root CA yang disertakan di source. Perbarui sertifikat tersebut sebelum masa berlakunya habis atau jika rantai sertifikat Supabase berubah.

Untuk instalasi baru, salin `config.example.h` menjadi `config.h` dan isi kredensial awal sebelum kompilasi. `config.h` diabaikan oleh Git.
