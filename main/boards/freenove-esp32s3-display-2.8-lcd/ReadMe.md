# Freenove ESP32-S3 ESP32 S3 Capacitive Touch Display CYD WiFi BT, 2.8 Inch 240x320 IPS Screen

[product](https://store.freenove.com/products/fnk0104)

Official github: [freenove-esp32s3-display-2.8-lcd](https://github.com/Freenove/Freenove_ESP32_S3_Display)

Likely the same hardware design as [LCD wiki ES3C28P/ES3N28P](https://www.lcdwiki.com/2.8inch_ESP32-S3_Display)

## Local build preferences

The project defaults already select 16 MB flash and `partitions/v2/16m.csv`.
Language and wake word are selected through build arguments instead of board config.
To retain the local English / “Hi, ESP” configuration with the AFE engine:

```sh
python3 scripts/build.py freenove-esp32s3-display-2.8-lcd --name freenove-esp32s3-display-2.8-lcd --language en-US --wake-word wn9_hiesp
```

For the Lite engine, select `--wake-word wn9s_hiesp` instead.
