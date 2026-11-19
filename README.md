# Innova Carty – Embedded Application (Smart Cart ESP32)

Firmware del carrito inteligente **Innova Carty** (prototipo `CART-0427`). Corre en un ESP32 DevKitC, lee los productos por RFID, los muestra en una pantalla OLED con un menú operado con joystick y se comunica con los Web Services de Innova Carty desplegados en Render.

- **Startup:** Innova Carty · UPC 1ASI0572 Desarrollo de Soluciones IoT · NRC 8721
- **Versión:** 5.4
- **Backend:** https://innova-carty-backend.onrender.com/api/v1 ([Swagger UI](https://innova-carty-backend.onrender.com/swagger-ui.html))
- **Repositorios relacionados:** [backend](https://github.com/8721-Desarrollo-de-Soluciones-IOT/innova-carty-backend) · [web console](https://github.com/8721-Desarrollo-de-Soluciones-IOT/innova-carty-frontend-web-app) · [app móvil](https://github.com/8721-Desarrollo-de-Soluciones-IOT/innova-carty-mobile-app)

## Funcionalidades

| Funcionalidad | User Story |
| :--- | :---: |
| Lee los tags RFID (MFRC522) y los reporta al backend con `PUT /devices/carts/{id}/state` y la cabecera `X-Device-Key` | TS01, US06 |
| Muestra los productos, el total y el presupuesto del comprador en la pantalla OLED | US05, US04 |
| Menú con joystick: ver la compra, vincular la app (QR), pagar (QR), quitar producto, pedir ayuda y saldo de la tarjeta | US05, US08 |
| QR de vinculación `INNOVACARTY\|CART-0427\|LINK` y QR de pago `INNOVACARTY\|CART-0427\|PAY\|total` que lee la app | US05, US08 |
| Consulta su estado cada 2 s (`GET /devices/carts/{id}`) para enterarse del pago hecho en la app o del desbloqueo desde la consola | US08, TS03 |
| Detecta la puerta de salida por BLE (beacon `INNOVA-SALIDA…`) y bloquea la rueda con el servo si el carrito sale sin pagar | TS01 |
| Envía eventos al backend (`POST /devices/carts/{id}/events`): ayuda, salida, pago con tarjeta, desbloqueo local, etc. | TS01 |
| Guarda el carrito en la memoria flash (NVS) y lo recupera tras un reinicio; informa el motivo del reinicio | — |
| Balanza HX711 opcional (`USAR_BALANZA`) para la verificación de peso | US06 |

## Hardware

| Componente | Pin(es) del ESP32 |
| :--- | :--- |
| Lector RFID MFRC522 (SPI) | SS 5, RST 21, SCK 18, MOSI 23, MISO 19 |
| Pantalla OLED SSD1306 128x64 (I2C) | SDA 26, SCL 27 |
| LEDs (OK, aviso, bloqueo) | 25, 17, 22 |
| Buzzer | 32 |
| Botón | 13 |
| Joystick (SW, VRx, VRy) | 14, 34, 35 |
| Servo de bloqueo de rueda | 33 |
| Celda de carga HX711 (DT, SCK) | 16, 4 |

## Requisitos

- Arduino IDE 2.x con el paquete **esp32** de Espressif.
- Placa: **ESP32 Dev Module** · Partition Scheme: **Huge APP (3MB No OTA)** (el BLE y el cliente HTTPS no caben en la partición por defecto).
- Librerías (Library Manager): **MFRC522**, **Adafruit SSD1306**, **Adafruit GFX Library**, **HX711 Arduino Library** (Bogdan Necula) y **NimBLE-Arduino** 2.x (h2zero).

## Configuración y carga

1. Clona el repositorio y abre `InnovaCarty/InnovaCarty.ino` en Arduino IDE.
2. Copia `InnovaCarty/secrets.example.h` como `InnovaCarty/secrets.h` y completa:
   - `WIFI1_SSID` / `WIFI1_PASS` y `WIFI2_SSID` / `WIFI2_PASS`: dos redes de 2.4 GHz (el carrito usa la de mejor señal).
   - `DEVICE_KEY`: el mismo valor de la variable `DEVICE_API_KEY` configurada en Render.

   `secrets.h` está en `.gitignore`, así que tus claves nunca se suben al repositorio.
3. Selecciona la placa y el esquema de particiones indicados, conecta el ESP32 por USB y presiona **Upload**.
4. Abre el monitor serie a **115200** baudios: verás la conexión Wi-Fi, el motivo del reinicio y las respuestas del backend. En la Web Console el carrito `CART-0427` aparece en línea.

> En el plan gratuito de Render el backend se suspende tras 15 minutos sin uso; la primera solicitud del carrito puede tardar cerca de un minuto.

## Estructura

```
innova-carty-embedded-app/
├── InnovaCarty/
│   ├── InnovaCarty.ino        # firmware del carrito (v5.4)
│   └── secrets.example.h      # plantilla de claves (copiar como secrets.h)
├── .gitignore
└── README.md
```

## Historial de versiones

| Versión | Cambios |
| :--- | :--- |
| 5.4 | Guarda el carrito en flash y lo recupera tras un reinicio; informa el motivo del reinicio. |
| 5.3 | BLE con NimBLE (más liviano) para dejar memoria libre al cliente HTTPS. |
| 5.x | Conexión con el backend (Render + Supabase), menú con joystick, QR de vinculación y de pago. |
