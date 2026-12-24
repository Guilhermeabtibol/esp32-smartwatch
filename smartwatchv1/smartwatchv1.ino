// Smartwatch com HW-724 (ESP32 + OLED 0,96")
// Botoes: Subir = 15, Descer = 13, OK = 14
// Segurar OK volta uma tela, em qualquer lugar.
#include <Wire.h>
#include <U8g2lib.h>
#include <BLE.h>
#include <Preferences.h>
#include <sys/time.h>
#include <time.h>

enum Tela { RELOGIO, MENU, TOCANDO, CRONOMETRO, TIMER, LANTERNA, AJUSTES, DIAGNOSTICO };

U8G2_SSD1306_128X64_NONAME_F_HW_I2C tela(U8G2_R0, U8X8_PIN_NONE);
Preferences memoria;

#define LETRA  u8g2_font_6x12_tf
#define GRANDE u8g2_font_logisoso32_tn
#define MEDIA  u8g2_font_logisoso24_tn

// ==================== Bluetooth ====================
#define SERVICO "7a1e0010-5c3b-4b7e-9f55-2412202600a1"
#define MUSICA  "7a1e0011-5c3b-4b7e-9f55-2412202600a1"  // notebook -> relogio
#define COMANDO "7a1e0012-5c3b-4b7e-9f55-2412202600a1"  // relogio -> notebook
#define HORA    "7a1e0013-5c3b-4b7e-9f55-2412202600a1"  // notebook -> relogio

BLECharacteristic comando;
volatile bool conectado = false;
volatile bool temHora = false;
SemaphoreHandle_t trava;
String recebido = "";  // "estado\ntitulo\nartista"

void aoConectar(BLEServer servidor, const BLEConnInfo &conn) {
  conectado = true;
}

void aoDesconectar(BLEServer servidor, const BLEConnInfo &conn, uint8_t motivo) {
  conectado = false;
  servidor.startAdvertising();
}

void aoReceberMusica(BLECharacteristic c, const BLEConnInfo &conn) {
  String valor = c.getStringValue();
  xSemaphoreTake(trava, portMAX_DELAY);
  recebido = valor;
  xSemaphoreGive(trava);
}

// Recebe os segundos ja no horario local
void aoReceberHora(BLECharacteristic c, const BLEConnInfo &conn) {
  long long segundos = atoll(c.getStringValue().c_str());
  if (segundos < 1700000000LL) return;  // valor invalido
  struct timeval agora = {};
  agora.tv_sec = (time_t)segundos;
  settimeofday(&agora, nullptr);
  temHora = true;
}

bool iniciaBluetooth() {
  if (!BLE.begin("Watch")) {
    Serial.println("Erro ao ligar o Bluetooth");
    return false;
  }
  BLEServer servidor = BLE.createServer();
  servidor.onConnect(aoConectar);
  servidor.onDisconnect(aoDesconectar);

  BLEService servico = servidor.createService(BLEUUID(SERVICO));
  servico.createCharacteristic(BLEUUID(MUSICA), BLEProperty::Write, BLEPermission::WriteOpen)
         .onWrite(aoReceberMusica);
  servico.createCharacteristic(BLEUUID(HORA), BLEProperty::Write, BLEPermission::WriteOpen)
         .onWrite(aoReceberHora);
  comando = servico.createCharacteristic(
    BLEUUID(COMANDO), BLEProperty::Read | BLEProperty::Notify, BLEPermission::ReadOpen);
  servidor.start();

  BLEAdvertising anuncio = BLE.getAdvertising();
  anuncio.addServiceUUID(BLEUUID(SERVICO));
  if (!anuncio.start()) {
    Serial.println("Erro ao anunciar o Bluetooth");
    return false;
  }
  return true;
}

void envia(const char *texto) {
  if (!conectado) return;
  comando.setValue(String(texto));
  comando.notify();
}

// ==================== Botoes ====================
const int botoes[] = {15, 13, 14};  // subir, descer, OK
bool antes[] = {false, false, false};
const unsigned long SEGURAR = 600;
unsigned long okDesde = 0;
bool jaSegurou = false;

bool apertou(int i) {
  bool agora = digitalRead(botoes[i]) == LOW;
  bool clicou = agora && !antes[i];
  antes[i] = agora;
  return clicou;
}

// 1 = toque curto (ao soltar), 2 = segurou, 0 = nada
int leOk() {
  bool agora = digitalRead(botoes[2]) == LOW;
  int resultado = 0;
  if (agora && !antes[2]) {
    okDesde = millis();
    jaSegurou = false;
  } else if (agora && !jaSegurou && millis() - okDesde > SEGURAR) {
    jaSegurou = true;
    resultado = 2;
  } else if (!agora && antes[2] && !jaSegurou) {
    resultado = 1;
  }
  antes[2] = agora;
  return resultado;
}

// ==================== Estado ====================
Tela atual = RELOGIO;
unsigned long entrouEm = 0;

const char *itens[] = {"Musica", "Cronometro", "Timer", "Lanterna", "Ajustes", "Diagnostico"};
const Tela destinos[] = {TOCANDO, CRONOMETRO, TIMER, LANTERNA, AJUSTES, DIAGNOSTICO};
const int total = 6;
int selecionado = 0;
int primeiro = 0;  // primeiro item visivel

// Cronometro
bool cronoRodando = false;
unsigned long cronoInicio = 0, cronoSoma = 0;

// Timer
int timerMinutos = 5;
bool timerRodando = false, alarme = false;
unsigned long timerFim = 0, timerResta = 0;  // timerResta > 0 = pausado

// Ajustes
int brilho = 1;       // 0 baixo, 1 medio, 2 alto
int apagarTela = 1;   // 0 = 15 s, 1 = 30 s, 2 = nunca
int ajuste = 0;       // linha marcada
const int niveis[] = {1, 100, 255};
const char *nomesBrilho[] = {"baixo", "medio", "alto"};
const unsigned long tempos[] = {15000, 30000, 0};
const char *nomesTempo[] = {"15 s", "30 s", "nunca"};

// Verificacoes
const char *nomesBotoes[] = {"Sobe", "Desce", "OK"};
bool okBluetooth = false, okMemoria = false;
bool visto[] = {false, false, false};       // botoes testados no Diagnostico
unsigned long apertadoDesde[] = {0, 0, 0};  // 0 = solto
const unsigned long PRESO = 8000;           // apertado por 8 s = preso

bool apagada = false;
unsigned long ultimoToque = 0;

void abre(Tela nova) {
  atual = nova;
  entrouEm = millis();
  if (nova == DIAGNOSTICO) {
    for (int i = 0; i < 3; i++) visto[i] = false;
  }
}

// ==================== Desenho ====================
// Centraliza; se nao couber, o texto fica passando
void linha(const String &texto, int y) {
  int largura = tela.getUTF8Width(texto.c_str());
  if (largura <= 128) {
    tela.drawUTF8((128 - largura) / 2, y, texto.c_str());
    return;
  }
  int volta = largura + 30;
  int x = -(int)((millis() / 30) % volta);
  tela.drawUTF8(x, y, texto.c_str());
  tela.drawUTF8(x + volta, y, texto.c_str());
}

void barraVoltar() {
  if (!antes[2] || jaSegurou || atual == RELOGIO) return;
  unsigned long tempo = millis() - okDesde;
  if (tempo < 150) return;
  tela.drawBox(0, 62, min(128UL, tempo * 128 / SEGURAR), 2);
}

bool musicaAtual(bool &tocando, String &titulo, String &artista) {
  if (!conectado) return false;
  xSemaphoreTake(trava, portMAX_DELAY);
  String dados = recebido;
  xSemaphoreGive(trava);
  int a = dados.indexOf('\n');
  int b = dados.indexOf('\n', a + 1);
  if (a <= 0 || b < 0) return false;
  tocando = dados.substring(0, a) == "Playing";
  titulo = dados.substring(a + 1, b);
  artista = dados.substring(b + 1);
  return true;
}

void desenhaRelogio() {
  char texto[24];
  time_t agora = time(nullptr);
  struct tm t;
  gmtime_r(&agora, &t);

  // Topo: musica tocando, timer ou estado da conexao
  bool tocando = false;
  String titulo, artista;
  if (timerRodando) {
    unsigned long s = (timerFim - millis()) / 1000 + 1;
    snprintf(texto, sizeof(texto), "Timer %lu:%02lu", s / 60, s % 60);
    linha(texto, 9);
  } else if (musicaAtual(tocando, titulo, artista) && tocando) {
    linha(titulo, 9);
  } else {
    linha(conectado ? "Conectado" : "Sem conexao", 9);
  }

  tela.setFont(GRANDE);
  if (temHora) snprintf(texto, sizeof(texto), "%02d:%02d", t.tm_hour, t.tm_min);
  else snprintf(texto, sizeof(texto), "--:--");
  tela.drawStr((128 - tela.getStrWidth(texto)) / 2, 47, texto);
  tela.setFont(LETRA);

  if (temHora) {
    const char *dias[] = {"Dom", "Seg", "Ter", "Qua", "Qui", "Sex", "Sáb"};
    snprintf(texto, sizeof(texto), "%s %02d/%02d  :%02d",
             dias[t.tm_wday], t.tm_mday, t.tm_mon + 1, t.tm_sec);
    linha(texto, 61);
  } else {
    linha("Abra o relogio.py", 61);
  }
}

void desenhaMenu() {
  for (int i = 0; i < 3; i++) {
    int item = primeiro + i;
    int y = i * 21;
    if (item == selecionado) {
      tela.drawBox(0, y, 122, 19);
      tela.setDrawColor(0);
    }
    tela.drawStr(6, y + 13, itens[item]);
    tela.setDrawColor(1);
  }
  // Barra de rolagem
  tela.drawVLine(126, 0, 61);
  tela.drawBox(125, primeiro * 61 / total, 3, 3 * 61 / total);
}

void desenhaTocando() {
  bool tocando = false;
  String titulo, artista;
  if (!musicaAtual(tocando, titulo, artista)) {
    linha(conectado ? "Nada tocando" : "Sem notebook", 26);
    linha("Segure OK: voltar", 54);
    return;
  }
  linha(titulo, 12);
  linha(artista, 29);
  if (millis() - entrouEm < 3000) {
    linha("Segure OK: voltar", 53);
    return;
  }
  tela.drawTriangle(34, 42, 34, 54, 26, 48);
  tela.drawBox(24, 42, 2, 13);
  if (tocando) {
    tela.drawBox(59, 42, 4, 13);
    tela.drawBox(66, 42, 4, 13);
  } else {
    tela.drawTriangle(59, 41, 59, 55, 70, 48);
  }
  tela.drawTriangle(94, 42, 94, 54, 102, 48);
  tela.drawBox(102, 42, 2, 13);
}

void desenhaTempo(const char *titulo, const char *valor, const char *ajuda) {
  linha(titulo, 9);
  tela.setFont(MEDIA);
  tela.drawStr((128 - tela.getStrWidth(valor)) / 2, 41, valor);
  tela.setFont(LETRA);
  linha(ajuda, 57);
}

void desenhaCronometro() {
  unsigned long ms = cronoSoma + (cronoRodando ? millis() - cronoInicio : 0);
  char valor[16];
  if (ms < 3600000UL)
    snprintf(valor, sizeof(valor), "%02lu:%02lu.%lu",
             ms / 60000, ms / 1000 % 60, ms / 100 % 10);
  else
    snprintf(valor, sizeof(valor), "%lu:%02lu:%02lu",
             ms / 3600000, ms / 60000 % 60, ms / 1000 % 60);
  desenhaTempo("Cronometro", valor, cronoRodando ? "OK: parar" : "OK: ir  Desce: zerar");
}

void desenhaTimer() {
  char valor[16];
  unsigned long s = timerMinutos * 60UL;
  const char *ajuda = "Sobe/Desce  OK: ir";
  if (timerRodando) {
    s = (timerFim - millis()) / 1000 + 1;
    ajuda = "OK: pausar";
  } else if (timerResta > 0) {
    s = timerResta / 1000 + 1;
    ajuda = "OK: ir  Desce: zerar";
  }
  snprintf(valor, sizeof(valor), "%02lu:%02lu", s / 60, s % 60);
  desenhaTempo("Timer", valor, ajuda);
}

void desenhaAjustes() {
  char texto[24];
  linha("Ajustes", 9);
  for (int i = 0; i < 2; i++) {
    int y = 14 + i * 17;
    if (i == 0) snprintf(texto, sizeof(texto), "Brilho: %s", nomesBrilho[brilho]);
    else snprintf(texto, sizeof(texto), "Apagar: %s", nomesTempo[apagarTela]);
    if (i == ajuste) {
      tela.drawBox(0, y, 128, 16);
      tela.setDrawColor(0);
    }
    tela.drawStr(6, y + 12, texto);
    tela.setDrawColor(1);
  }
  linha("OK: mudar", 58);
}

// Mostra o que esta funcionando agora; aperte os botoes para testar
void desenhaDiagnostico() {
  char texto[24];
  for (int i = 0; i < 3; i++) {
    int x = i * 43;
    if (visto[i]) {
      tela.drawBox(x, 0, 42, 14);
      tela.setDrawColor(0);
    } else {
      tela.drawFrame(x, 0, 42, 14);
    }
    tela.drawStr(x + (42 - tela.getStrWidth(nomesBotoes[i])) / 2, 10, nomesBotoes[i]);
    tela.setDrawColor(1);
  }
  const char *estado = !okBluetooth ? "ERRO" : conectado ? "conectado" : "esperando";
  snprintf(texto, sizeof(texto), "Bluetooth %s", estado);
  tela.drawStr(0, 25, texto);
  snprintf(texto, sizeof(texto), "Hora      %s", temHora ? "certa" : "falta");
  tela.drawStr(0, 36, texto);
  snprintf(texto, sizeof(texto), "Chip %.0f C  RAM %uK", temperatureRead(), (unsigned)(ESP.getFreeHeap() / 1024));
  tela.drawStr(0, 47, texto);
  linha("Segure OK: voltar", 59);
}

int botaoPreso() {
  for (int i = 0; i < 3; i++) {
    if (apertadoDesde[i] && millis() - apertadoDesde[i] > PRESO) return i;
  }
  return -1;
}

void desenhaPreso(int i) {
  char texto[24];
  linha("BOTAO PRESO", 14);
  snprintf(texto, sizeof(texto), "%s (pino %d)", nomesBotoes[i], botoes[i]);
  linha(texto, 34);
  linha("Solte ou gire 90o", 52);
}

// Uma linha da verificacao inicial, na tela e no Serial Monitor
void mostraTeste(const char *nome, bool ok, const char *falha, int y) {
  tela.drawStr(0, y, nome);
  tela.drawStr(74, y, ok ? "OK" : falha);
  tela.sendBuffer();
  Serial.printf("%-10s %s\n", nome, ok ? "OK" : falha);
}

void verificaTudo() {
  Serial.println("\n=== Verificando o relogio ===");
  tela.clearBuffer();
  linha("Verificando...", 9);

  Wire.beginTransmission(0x3C);
  bool okTela = Wire.endTransmission() == 0;
  mostraTeste("Tela", okTela, "ERRO", 23);

  mostraTeste("Memoria", okMemoria, "ERRO", 35);

  int preso = -1;
  for (int i = 0; i < 3; i++) {
    if (digitalRead(botoes[i]) == LOW) preso = i;
  }
  char falha[16] = "";
  if (preso >= 0) snprintf(falha, sizeof(falha), "%s?", nomesBotoes[preso]);
  mostraTeste("Botoes", preso < 0, falha, 47);

  okBluetooth = iniciaBluetooth();
  mostraTeste("Bluetooth", okBluetooth, "ERRO", 59);

  bool tudo = okTela && okMemoria && preso < 0 && okBluetooth;
  Serial.println(tudo ? "Tudo certo!" : "Algo falhou, veja acima.");
  delay(tudo ? 1500 : 5000);
}

void desenhaAlarme() {
  bool pisca = millis() / 400 % 2;
  if (pisca) {
    tela.drawBox(0, 0, 128, 64);
    tela.setDrawColor(0);
  }
  tela.setFontMode(1);
  linha("O TEMPO ACABOU!", 30);
  linha("Aperte um botao", 48);
  tela.setFontMode(0);
  tela.setDrawColor(1);
}

void desenha() {
  tela.clearBuffer();
  int preso = botaoPreso();
  if (alarme) {
    desenhaAlarme();
  } else if (preso >= 0) {
    desenhaPreso(preso);
  } else {
    switch (atual) {
      case RELOGIO:    desenhaRelogio(); break;
      case MENU:       desenhaMenu(); break;
      case TOCANDO:    desenhaTocando(); break;
      case CRONOMETRO: desenhaCronometro(); break;
      case TIMER:      desenhaTimer(); break;
      case LANTERNA:   tela.drawBox(0, 0, 128, 64); break;
      case AJUSTES:    desenhaAjustes(); break;
      case DIAGNOSTICO: desenhaDiagnostico(); break;
    }
    if (atual != LANTERNA) barraVoltar();
  }
  tela.sendBuffer();
}

// ==================== Acoes ====================
void trataBotoes(bool subir, bool descer, int ok) {
  if (ok == 2) {  // segurar: volta uma tela
    if (atual == LANTERNA) tela.setContrast(niveis[brilho]);
    if (atual == MENU || atual == RELOGIO) abre(RELOGIO);
    else abre(MENU);
    return;
  }

  switch (atual) {
    case RELOGIO:
      if (ok || subir || descer) abre(MENU);
      break;

    case MENU:
      if (descer) selecionado = (selecionado + 1) % total;
      if (subir) selecionado = (selecionado + total - 1) % total;
      if (selecionado < primeiro) primeiro = selecionado;
      if (selecionado > primeiro + 2) primeiro = selecionado - 2;
      if (ok) {
        abre(destinos[selecionado]);
        if (atual == LANTERNA) tela.setContrast(255);
      }
      break;

    case TOCANDO:
      if (subir) envia("anterior");
      if (descer) envia("proxima");
      if (ok) envia("tocar");
      break;

    case CRONOMETRO:
      if (ok) {
        if (cronoRodando) cronoSoma += millis() - cronoInicio;
        else cronoInicio = millis();
        cronoRodando = !cronoRodando;
      }
      if (descer && !cronoRodando) cronoSoma = 0;
      break;

    case TIMER:
      if (ok) {
        if (timerRodando) {
          timerResta = timerFim - millis();
          timerRodando = false;
        } else {
          timerFim = millis() + (timerResta > 0 ? timerResta : timerMinutos * 60000UL);
          timerResta = 0;
          timerRodando = true;
        }
      } else if (!timerRodando) {
        if (timerResta > 0) {
          if (descer) timerResta = 0;
        } else {
          if (subir && timerMinutos < 99) timerMinutos++;
          if (descer && timerMinutos > 1) timerMinutos--;
        }
      }
      break;

    case AJUSTES:
      if (subir || descer) ajuste = 1 - ajuste;
      if (ok) {
        if (ajuste == 0) {
          brilho = (brilho + 1) % 3;
          tela.setContrast(niveis[brilho]);
          memoria.putInt("brilho", brilho);
        } else {
          apagarTela = (apagarTela + 1) % 3;
          memoria.putInt("apagar", apagarTela);
        }
      }
      break;

    default:
      break;
  }
}

void acorda() {
  ultimoToque = millis();
  if (apagada) {
    tela.setPowerSave(0);
    apagada = false;
  }
}

void setup() {
  Serial.begin(115200);
  for (int pino : botoes) pinMode(pino, INPUT_PULLUP);
  trava = xSemaphoreCreateMutex();

  okMemoria = memoria.begin("watch");
  brilho = constrain(memoria.getInt("brilho", 1), 0, 2);
  apagarTela = constrain(memoria.getInt("apagar", 1), 0, 2);

  Wire.begin(5, 4);  // SDA, SCL
  tela.begin();
  tela.setContrast(niveis[brilho]);
  tela.setFont(LETRA);
  verificaTudo();
  ultimoToque = millis();
}

void loop() {
  static bool ignorar = false;  // ignora o toque que acordou a tela
  bool subir = apertou(0);
  bool descer = apertou(1);
  int ok = leOk();
  bool algum = antes[0] || antes[1] || antes[2];
  for (int i = 0; i < 3; i++) {
    if (!antes[i]) apertadoDesde[i] = 0;
    else if (!apertadoDesde[i]) apertadoDesde[i] = millis();
    if (antes[i] && atual == DIAGNOSTICO) visto[i] = true;
  }

  if (timerRodando && (long)(millis() - timerFim) >= 0) {
    timerRodando = false;
    alarme = true;
    acorda();
  }

  if (algum) {
    if (apagada) ignorar = true;
    if (alarme) {
      alarme = false;
      ignorar = true;
    }
    acorda();
  }

  if (ignorar) {
    if (!algum) ignorar = false;
  } else if (subir || descer || ok) {
    trataBotoes(subir, descer, ok);
  }

  bool ocupada = alarme || atual == LANTERNA;
  if (!apagada && !ocupada && tempos[apagarTela] > 0 &&
      millis() - ultimoToque > tempos[apagarTela]) {
    apagada = true;
    abre(RELOGIO);
    tela.setPowerSave(1);
  }

  if (!apagada) desenha();
  delay(apagada ? 30 : 10);
}