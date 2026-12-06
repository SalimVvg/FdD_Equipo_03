/*
- AquaGuard - ESP32 PRINCIPAL
- - Crea el AP "AquaGuard_AP" (192.168.4.1)
- - Pagina de telemetria (/) y de control manual con camara (/control)
- - La ESP32-CAM debe tener la IP fija CAM_IP (sketch de la camara: local_IP)
 *
- Subir ESTE codigo a la ESP32 principal (la de los motores), NO a la camara.
 */
#include <WiFi.h>
#include <WebServer.h>
#include <Wire.h>
#include <LittleFS.h>

#define PIN_IR      27
#define H2_MD_LPWM  14
#define H2_MD_RPWM  25
#define H3_MI_LPWM  32
#define H3_MI_RPWM  33

// IP fija de la ESP32-CAM. Debe coincidir con local_IP del sketch de la camara.
#define CAM_IP "192.168.4.2"

const char* ssid_ap = "AquaGuard_AP";
const char* pass_ap = "12345678";

WebServer server(80);

// Lee una pagina HTML almacenada en LittleFS.
String leerPagina(const char* ruta) {
  File archivo = LittleFS.open(ruta, "r");
  if (!archivo) {
    Serial.printf("No se pudo abrir %s. Verifica la carpeta data/ y LittleFS.\n", ruta);
    return "";
  }
  String contenido = archivo.readString();
  archivo.close();
  return contenido;
}

bool modoManual = false;
int velocidadPWM = 180;
String accionActual = "STOP";
float voltajeBus = 0.0;
float corrienteAmp = 0.0;
float potenciaWatt = 0.0;
bool objetoDetectado = false;
bool ina226Activo = false;
double energiaWh = 0.0;                 // energia acumulada (integral de la potencia en el tiempo)
unsigned long ultimoCalculoE = 0;

// Seguridad en modo manual
unsigned long ultimoCmd = 0;                    // ultima orden recibida
long ultimaSeq = 0;                             // ultimo numero de secuencia aceptado
const unsigned long TIMEOUT_CMD_MS = 800;       // sin ordenes -> STOP

void iniciarINA226() {
  Wire.begin(22, 21);   // SDA = GPIO 22, SCL = GPIO 21
  Wire.beginTransmission(0x40);
  if (Wire.endTransmission() == 0) {
    ina226Activo = true;
    Wire.beginTransmission(0x40);
    Wire.write(0x00);
    Wire.write(0x45);
    Wire.write(0x27);
    Wire.endTransmission();
  }
}

void leerINA226() {
  if (!ina226Activo) return;
  Wire.beginTransmission(0x40);
  Wire.write(0x02);
  Wire.endTransmission();
  Wire.requestFrom(0x40, 2);
  if (Wire.available() == 2) {
    uint16_t rawBus = (Wire.read() << 8) | Wire.read();
    voltajeBus = rawBus * 0.00125;
  }
  Wire.beginTransmission(0x40);
  Wire.write(0x01);
  Wire.endTransmission();
  Wire.requestFrom(0x40, 2);
  if (Wire.available() == 2) {
    int16_t rawShunt = (Wire.read() << 8) | Wire.read();
    corrienteAmp = abs((rawShunt * 0.0000025) / 0.10);
  }
  potenciaWatt = voltajeBus * corrienteAmp;

  // Energia acumulada en Wh (potencia x tiempo transcurrido)
  unsigned long ahora = millis();
  if (ultimoCalculoE != 0) energiaWh += potenciaWatt * ((ahora - ultimoCalculoE) / 3600000.0);
  ultimoCalculoE = ahora;
}

void aplicarMotores(String cmd) {
  accionActual = cmd;
  if (cmd == "FWD") {
    analogWrite(H2_MD_LPWM, 0); analogWrite(H2_MD_RPWM, velocidadPWM);
    analogWrite(H3_MI_LPWM, 0); analogWrite(H3_MI_RPWM, velocidadPWM);
  } else if (cmd == "BWD") {
    analogWrite(H2_MD_RPWM, 0); analogWrite(H2_MD_LPWM, velocidadPWM);
    analogWrite(H3_MI_RPWM, 0); analogWrite(H3_MI_LPWM, velocidadPWM);
  } else if (cmd == "LEFT") {
    analogWrite(H2_MD_LPWM, 0); analogWrite(H2_MD_RPWM, velocidadPWM);
    analogWrite(H3_MI_RPWM, 0); analogWrite(H3_MI_LPWM, velocidadPWM / 2);
  } else if (cmd == "RIGHT") {
    analogWrite(H2_MD_RPWM, 0); analogWrite(H2_MD_LPWM, velocidadPWM / 2);
    analogWrite(H3_MI_LPWM, 0); analogWrite(H3_MI_RPWM, velocidadPWM);
  } else {
    accionActual = "STOP";
    analogWrite(H2_MD_LPWM, 0); analogWrite(H2_MD_RPWM, 0);
    analogWrite(H3_MI_LPWM, 0); analogWrite(H3_MI_RPWM, 0);
  }
}

// ======================================================
// PAGINA PRINCIPAL (telemetria)
// ======================================================
// ======================================================
// PAGINA DE CONTROL + CAMARA
// Marcadores reemplazados en el servidor: %CAM_IP% y %VEL%
// ======================================================
void setup() {
  Serial.begin(115200);

  if (!LittleFS.begin(true)) {
    Serial.println("Error al montar LittleFS");
  } else {
    Serial.println("LittleFS montado correctamente");
  }
  pinMode(PIN_IR, INPUT);   // usa la resistencia fisica soldada en la galleta
  pinMode(H2_MD_LPWM, OUTPUT);
  pinMode(H2_MD_RPWM, OUTPUT);
  pinMode(H3_MI_LPWM, OUTPUT);
  pinMode(H3_MI_RPWM, OUTPUT);
  aplicarMotores("STOP");

  iniciarINA226();
  WiFi.softAP(ssid_ap, pass_ap);

  Serial.print("AP IP: ");
  Serial.println(WiFi.softAPIP());
  Serial.printf("INA226: %s\n", ina226Activo ? "OK" : "NO detectado");
  Serial.println("Camara esperada en: http://" CAM_IP ":81/stream");

  server.on("/", []() {
    modoManual = false;
    aplicarMotores("STOP");
    String pagina = leerPagina("/index.html");
    if (pagina.length() == 0) {
      server.send(500, "text/plain", "No se encontro /index.html en LittleFS");
      return;
    }
    server.send(200, "text/html; charset=utf-8", pagina);
  });

  server.on("/control", []() {
    modoManual = true;
    ultimaSeq = 0;
    ultimoCmd = millis();
    aplicarMotores("STOP");
    String pagina = leerPagina("/control.html");
    if (pagina.length() == 0) {
      server.send(500, "text/plain", "No se encontro /control.html en LittleFS");
      return;
    }
    pagina.replace("%CAM_IP%", CAM_IP);
    pagina.replace("%VEL%", String(velocidadPWM));
    server.send(200, "text/html; charset=utf-8", pagina);
  });

  server.on("/cmd", []() {
    if (modoManual) {
      long s = server.arg("s").toInt();      // 0 = sin secuencia (p. ej. sendBeacon)
      if (s == 0 || s > ultimaSeq) {         // ignora ordenes que llegan desordenadas
        if (s != 0) ultimaSeq = s;
        ultimoCmd = millis();
        aplicarMotores(server.arg("dir"));
      }
    }
    server.send(200, "text/plain", "OK");
  });

  server.on("/vel", []() {
    velocidadPWM = constrain(server.arg("v").toInt(), 0, 255);
    if (accionActual != "STOP") aplicarMotores(accionActual);
    server.send(200, "text/plain", "OK");
  });

  server.on("/datos", []() {
    String json = "{\"v\":" + String(voltajeBus, 2) +
                  ",\"i\":" + String(corrienteAmp, 2) +
                  ",\"w\":" + String(potenciaWatt, 2) +
                  ",\"ir\":" + String(objetoDetectado ? "true" : "false") +
                  ",\"wh\":" + String(energiaWh, 3) +
                  ",\"ina\":" + String(ina226Activo ? "true" : "false") +
                  ",\"cli\":" + String(WiFi.softAPgetStationNum()) + "}";
    server.send(200, "application/json", json);
  });

  server.begin();
}

unsigned long ultimoMuestreo = 0;

void loop() {
  server.handleClient();

  // Seguridad en manual: si dejan de llegar ordenes (sin senal, dedo fuera, pagina cerrada), detener
  if (modoManual && accionActual != "STOP" && millis() - ultimoCmd > TIMEOUT_CMD_MS) {
    aplicarMotores("STOP");
  }

  if (millis() - ultimoMuestreo >= 200) {
    ultimoMuestreo = millis();
    leerINA226();
    int rawIR = digitalRead(PIN_IR);
    static int ultimoRawIR = -1;
    if (rawIR != ultimoRawIR) {              // diagnostico: imprime solo cuando cambia
      ultimoRawIR = rawIR;
      Serial.printf("IR pin %d = %d (0 = detectado)\n", PIN_IR, rawIR);
    }
    objetoDetectado = (rawIR == LOW);
    if (!modoManual) {
      aplicarMotores(objetoDetectado ? "STOP" : "FWD");
    }
  }
}