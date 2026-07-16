#include <Arduino.h>
#include <Adafruit_TinyUSB.h>
#include "hal_io.h"
#include "hal_flash.h"
#include "app.h"

void setup()
{
    
#ifdef STATION_DEBUG
    // Não requer fio serial: basta conectar o USB do CH32V303 ao PC.
    Serial.begin(115200);
    // Espera o host (monitor serial) efetivamente abrir a porta USB CDC dentro de um tempo.
    uint32_t t0 = millis();
    while (!Serial && (millis() - t0) < 2000) {
        delay(10);
    }
#endif

    hal_flash_dump_option_bytes();

    hal_io_init();
    app_init();
}

void loop()
{
    app_update();
}
