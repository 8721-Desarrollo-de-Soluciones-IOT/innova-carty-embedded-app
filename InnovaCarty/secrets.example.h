// Copia este archivo como secrets.h (en la misma carpeta) y completa tus datos.
// secrets.h esta en .gitignore: nunca subas tus claves al repositorio.
#pragma once

// Dos redes de 2.4 GHz: el carrito se conecta a la que tenga mejor senal.
const char* WIFI1_SSID = "WIFI_DE_TU_CASA";
const char* WIFI1_PASS = "CLAVE_WIFI_CASA";
const char* WIFI2_SSID = "HOTSPOT_DE_TU_CELULAR";
const char* WIFI2_PASS = "CLAVE_HOTSPOT";

// Debe ser igual a la variable DEVICE_API_KEY configurada en Render (header X-Device-Key).
const char* DEVICE_KEY = "TU_DEVICE_API_KEY";
