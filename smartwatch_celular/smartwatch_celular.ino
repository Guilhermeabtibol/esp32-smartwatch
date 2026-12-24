// Smartwatch com HW-724 (ESP32 + OLED 0,96") ligado ao celular pelo
// app "Bangle.js Gadgetbridge". O relogio se apresenta como um Bangle.js.
// Visual estilo matrix: chuva de caracteres, textos que se decodificam.
// Botoes: Subir = 15, Descer = 13, OK = 14. Segurar OK volta uma tela.
#include <Wire.h>
#include <U8g2lib.h>
#include <BLE.h>
#include <Preferences.h>
#include <sys/time.h>
#include <time.h>
#include "gb.h"

enum Tela { RELOGIO, MENU, MENSAGENS, AVISO, TOCANDO, CLIMA, ACHAR,
            CRONOMETRO, TIMER, LANTERNA, AJUSTES, DIAGNOSTICO };

struct Aviso {
  long id;
  String app, titulo, texto;
};

U8G2_SSD1306_128X64_NONAME_F_HW_I2C tela(U8G2_R0, U8X8_PIN_NONE);
Preferences memoria;

#define LETRA  u8g2_font_6x12_tf
#define CHUVA  u8g2_font_5x7_tr
#define GRANDE u8g2_font_logisoso32_tn
#define MEDIA  u8g2_font_logisoso24_tn

const char SIMBOLOS[] = "0123456789ABCDEFXZ$#@%&*+=<>:;|/\\?";
const int NSIMBOLOS = sizeof(SIMBOLOS) - 1;

// ==================== Bluetooth (Nordic UART) ====================
#define UART_SERVICO "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
#define UART_RX      "6e400002-b5a3-f393-e0a9-e50e24dcca9e"  // celular -> relogio
#define UART_TX      "6e400003-b5a3-f393-e0a9-e50e24dcca9e"  // relogio -> celular

BLECharacteristic saida;
volatile bool conectado = false;
volatile bool reconectou = false;  // manda versao e bateria na primeira linha
volatile uint16_t mtuAtual = 23;   // tamanho de pacote combinado com o celular
bool temHora = false;
SemaphoreHandle_t trava;
String entrada = "";  // bytes recebidos, ainda sem processar
String nomeBluetooth;

void aoConectar(BLEServer servidor, const BLEConnInfo &conn) {
  conectado = true;
  reconectou = true;
  mtuAtual = conn.getMTU();
  Serial.printf("[BLE] conectou: %s  MTU %u  pareado %d\n",
                conn.getAddress().toString().c_str(), conn.getMTU(), conn.isBonded());
}

void aoDesconectar(BLEServer servidor, const BLEConnInfo &conn, uint8_t motivo) {
  conectado = false;
  Serial.printf("[BLE] desconectou, motivo 0x%02X\n", motivo);
  // a biblioteca volta a anunciar sozinha (advertiseOnDisconnect)
}

// Roda na tarefa do Bluetooth: so guarda, o loop() processa
void aoReceber(BLECharacteristic c, const BLEConnInfo &conn) {
  String valor = c.getStringValue();
  Serial.printf("[BLE] recebeu %u bytes\n", valor.length());
  xSemaphoreTake(trava, portMAX_DELAY);
  if (entrada.length() < 4000) entrada += valor;
  xSemaphoreGive(trava);
}

bool iniciaBluetooth() {
  char nome[20];
  uint64_t mac = ESP.getEfuseMac();  // ultimos bytes do MAC, como no Bangle.js
  snprintf(nome, sizeof(nome), "Bangle.js %02x%02x",
           (unsigned)((mac >> 32) & 0xFF), (unsigned)((mac >> 40) & 0xFF));
  nomeBluetooth = nome;
  if (!BLE.begin(nomeBluetooth)) {
    Serial.println("Erro ao ligar o Bluetooth");
    return false;
  }
  BLEServer servidor = BLE.createServer();
  servidor.onConnect(aoConectar);
  servidor.onDisconnect(aoDesconectar);

  BLEService servico = servidor.createService(BLEUUID(UART_SERVICO));
  servico.createCharacteristic(BLEUUID(UART_RX), BLEProperty::Write | BLEProperty::WriteNR,
                               BLEPermission::WriteOpen)
         .onWrite(aoReceber);
  saida = servico.createCharacteristic(BLEUUID(UART_TX), BLEProperty::Read | BLEProperty::Notify,
                                       BLEPermission::ReadOpen);  // sem Read a biblioteca recusa
  saida.onSubscribe([](BLECharacteristic &c, const BLEConnInfo &conn, uint16_t valor) {
    Serial.printf("[BLE] celular %s as respostas (%u)\n", valor ? "assinou" : "cancelou", valor);
  });
  servidor.onMtuChanged([](BLEServer &s, const BLEConnInfo &conn, uint16_t mtu) {
    mtuAtual = mtu;
    Serial.printf("[BLE] MTU agora %u\n", mtu);
  });

  // Pareamento sem senha (Just Works), guardando o vinculo
  BLESecurity seguranca = BLE.getSecurity();
  seguranca.setIOCapability(BLEIOCapability::NoInputNoOutput);
  seguranca.setAuthenticationMode(true, false, true);
  seguranca.onAuthenticationComplete([](const BLEConnInfo &conn, bool ok) {
    Serial.printf("[BLE] pareamento %s\n", ok ? "OK" : "FALHOU");
  });
  servidor.start();

  BLEAdvertising anuncio = BLE.getAdvertising();
  anuncio.addServiceUUID(BLEUUID(UART_SERVICO));  // o nome vai na resposta de varredura
  if (!anuncio.start()) {
    Serial.println("Erro ao anunciar o Bluetooth");
    return false;
  }
  return true;
}

// Manda uma linha de JSON ao celular, em pedacos de 20 bytes
void envia(const String &json) {
  if (!conectado) return;
  String texto = json + "\r\n";  // como o Bangle.js: o Gadgetbridge corta o ultimo caractere antes do \n
  // Com MTU grande (o S23 combina 517) a linha vai inteira num pacote so.
  // Se nao couber, vai em pedacos; cada pedaco e repetido se o Bluetooth estiver ocupado.
  unsigned tam = max(20, (int)mtuAtual - 3);
  bool tudoOk = true;
  for (unsigned i = 0; i < texto.length(); i += tam) {
    unsigned n = min(tam, texto.length() - i);
    BTStatus st;
    for (int tentativa = 0; tentativa < 5; tentativa++) {
      st = saida.notify((const uint8_t *)texto.c_str() + i, n);
      if (st) break;
      delay(15);
    }
    if (!st) {
      tudoOk = false;
      Serial.printf("[BLE] falha ao enviar pedaco %u: %s\n", i / tam, st.toString());
    }
    delay(8);
  }
  Serial.printf("-> %s  (%u bytes, pacotes de %u%s)\n", json.c_str(), texto.length(), tam, tudoOk ? "" : ", COM FALHA");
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
  if (agora != antes[i]) Serial.printf("[botao] %s %s\n", i == 0 ? "Sobe" : "Desce", agora ? "apertou" : "soltou");
  antes[i] = agora;
  return clicou;
}

// 1 = toque curto (ao soltar), 2 = segurou, 0 = nada
int leOk() {
  bool agora = digitalRead(botoes[2]) == LOW;
  if (agora != antes[2]) Serial.printf("[botao] OK %s\n", agora ? "apertou" : "soltou");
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
Tela antesDoAviso = RELOGIO;
unsigned long entrouEm = 0;

const char *itens[] = {"Mensagens", "Musica", "Clima", "Achar celular", "Cronometro",
                       "Timer", "Lanterna", "Ajustes", "Diagnostico"};
const Tela destinos[] = {MENSAGENS, TOCANDO, CLIMA, ACHAR, CRONOMETRO,
                         TIMER, LANTERNA, AJUSTES, DIAGNOSTICO};
const int total = 9;
int selecionado = 0;
int primeiro = 0;  // primeiro item visivel

// Mensagens (avisos[0] e a mais nova)
const int MAX_AVISOS = 6;
Aviso avisos[MAX_AVISOS];
int nAvisos = 0;
int avisoAberto = 0;
int avisoSel = 0;
int rolagem = 0;
int naoLidas = 0;

// Musica
String musTitulo, musArtista;
bool musTocando = false, temMusica = false;

// Ligacao
bool chamando = false;
String chamadaNome;

// Clima
bool temClima = false;
int climaTemp = 0, climaMin = 0, climaMax = 0, climaUmid = 0;
String climaTexto, climaLocal;

// Achar
bool procurado = false;       // o celular quer achar o relogio
bool achandoCelular = false;  // o relogio pediu para o celular tocar

// Cronometro
bool cronoRodando = false;
unsigned long cronoInicio = 0, cronoSoma = 0;

// Timer
int timerMinutos = 5;
bool timerRodando = false, alarme = false;
unsigned long timerFim = 0, timerResta = 0;  // timerResta > 0 = pausado

// Ajustes
int brilho = 1;       // 0 baixo, 1 medio, 2 alto
int apagarTela = 2;   // 0 = 15 s, 1 = 30 s, 2 = nunca
bool chuvaLigada = true;
float fusoHoras = -3;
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
  rolagem = 0;
  if (nova == DIAGNOSTICO) {
    for (int i = 0; i < 3; i++) visto[i] = false;
  }
}

void acorda() {
  ultimoToque = millis();
  if (apagada) {
    tela.setPowerSave(0);
    apagada = false;
  }
}

// ==================== Efeitos matrix ====================
uint32_t mistura(uint32_t a, uint32_t b, uint32_t c) {
  uint32_t h = a * 73856093u ^ b * 19349663u ^ c * 83492791u;
  h ^= h >> 13;
  h *= 0x5bd1e995u;
  return h ^ (h >> 15);
}

// Revela o texto letra a letra; o que falta aparece como simbolos
String decodifica(const String &texto, unsigned long desde, int msPorLetra = 25) {
  int revelados = (millis() - desde) / msPorLetra;
  String r;
  int n = 0;
  for (unsigned i = 0; i < texto.length();) {
    unsigned char c = texto[i];
    int tam = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    if (n < revelados || c == ' ') r += texto.substring(i, i + tam);
    else r += SIMBOLOS[mistura(n, millis() / 50, 7) % NSIMBOLOS];
    i += tam;
    n++;
  }
  return r;
}

// Chuva de caracteres: 21 colunas de 6 px, linhas de 8 px
const int COLUNAS = 21;
float chuvaY[COLUNAS];    // posicao da ponta, em linhas
float chuvaVel[COLUNAS];  // linhas por segundo
uint8_t chuvaTam[COLUNAS];
unsigned long chuvaAntes = 0;

void novaGota(int c, bool espalhar) {
  chuvaY[c] = espalhar ? random(-8, 10) : random(-6, 0);
  chuvaVel[c] = random(40, 140) / 10.0;
  chuvaTam[c] = random(4, 12);
}

void iniciaChuva() {
  for (int c = 0; c < COLUNAS; c++) novaGota(c, true);
  chuvaAntes = millis();
}

void desenhaChuva() {
  unsigned long agora = millis();
  float dt = min(100UL, agora - chuvaAntes) / 1000.0;
  chuvaAntes = agora;
  tela.setFont(CHUVA);
  char letra[2] = {0, 0};
  for (int c = 0; c < COLUNAS; c++) {
    chuvaY[c] += chuvaVel[c] * dt;
    int ponta = (int)chuvaY[c];
    if (ponta - chuvaTam[c] > 8) novaGota(c, false);
    for (int k = 0; k < chuvaTam[c]; k++) {
      int lin = ponta - k;
      if (lin < 0 || lin > 7) continue;
      // cada celula troca de simbolo no seu proprio ritmo
      uint32_t h = mistura(c, lin, agora / (90 + (c * 37 + lin * 11) % 400));
      if (k > chuvaTam[c] / 2 && (h >> 9) % 3 == 0) continue;  // cauda falhada
      letra[0] = SIMBOLOS[h % NSIMBOLOS];
      int x = c * 6 + 1, y = lin * 8 + 7;
      if (k == 0) {  // ponta "acesa": invertida
        tela.drawBox(x - 1, y - 7, 6, 8);
        tela.setDrawColor(0);
        tela.drawStr(x, y, letra);
        tela.setDrawColor(1);
      } else {
        tela.drawStr(x, y, letra);
      }
    }
  }
  tela.setFont(LETRA);
}

// Faixa preta atras de um texto, para ler por cima da chuva
void limpa(int x, int y, int w, int h) {
  tela.setDrawColor(0);
  tela.drawBox(x, y, w, h);
  tela.setDrawColor(1);
}

// Falha rapida: uma faixa invertida passa pela tela de vez em quando
void falha() {
  unsigned long ciclo = millis() % 6000;
  if (ciclo > 140) return;
  int y = mistura(millis() / 6000, 3, 9) % 56;
  tela.setDrawColor(2);
  tela.drawBox(0, y, 128, 2 + ciclo / 50);
  tela.setDrawColor(1);
}

// Titulo de tela: barra invertida com texto decodificado
void titulo(const char *texto) {
  tela.drawBox(0, 0, 128, 12);
  tela.setDrawColor(0);
  String t = decodifica(texto, entrouEm);
  tela.drawUTF8(2, 10, t.c_str());
  tela.setDrawColor(1);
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

// Texto centralizado com faixa preta atras
void linhaSobre(const String &texto, int y) {
  int largura = min(128, (int)tela.getUTF8Width(texto.c_str()) + 4);
  limpa((128 - largura) / 2, y - 10, largura, 12);
  linha(texto, y);
}

void barraVoltar() {
  if (!antes[2] || jaSegurou || atual == RELOGIO) return;
  unsigned long tempo = millis() - okDesde;
  if (tempo < 150) return;
  tela.drawBox(0, 62, min(128UL, tempo * 128 / SEGURAR), 2);
}

// Quebra o texto em linhas que cabem na tela (fonte 6x12)
int quebra(const String &texto, String linhas[], int max) {
  int n = 0;
  String atual;
  unsigned i = 0;
  while (i <= texto.length() && n < max) {
    int fim = i;
    while (fim < (int)texto.length() && texto[fim] != ' ' && texto[fim] != '\n') fim++;
    String palavra = texto.substring(i, fim);
    String junto = atual.length() ? atual + " " + palavra : palavra;
    if (tela.getUTF8Width(junto.c_str()) <= 128) {
      atual = junto;
    } else {
      if (atual.length()) linhas[n++] = atual;
      atual = palavra;
      // palavra maior que a tela: corta
      while (n < max && tela.getUTF8Width(atual.c_str()) > 128) {
        int corte = 0, ultimo = 0;
        while (corte < (int)atual.length()) {
          unsigned char c = atual[corte];
          int prox = corte + (c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4);
          if (tela.getUTF8Width(atual.substring(0, prox).c_str()) > 128) break;
          ultimo = corte = prox;
        }
        if (ultimo == 0) ultimo = 1;
        linhas[n++] = atual.substring(0, ultimo);
        atual = atual.substring(ultimo);
      }
    }
    if (fim >= (int)texto.length() || texto[fim] == '\n') {
      if (n < max && (atual.length() || fim < (int)texto.length())) linhas[n++] = atual;
      atual = "";
    }
    i = fim + 1;
  }
  return n;
}

void desenhaRelogio() {
  char texto[24];
  time_t agora = time(nullptr);
  struct tm t;
  gmtime_r(&agora, &t);

  if (chuvaLigada) desenhaChuva();

  // Topo: timer, musica, mensagens ou conexao
  String topo;
  if (timerRodando) {
    unsigned long s = (timerFim - millis()) / 1000 + 1;
    snprintf(texto, sizeof(texto), "> timer %lu:%02lu", s / 60, s % 60);
    topo = texto;
  } else if (naoLidas > 0) {
    snprintf(texto, sizeof(texto), "> %d msg nova%s", naoLidas, naoLidas > 1 ? "s" : "");
    topo = texto;
  } else if (temMusica && musTocando && conectado) {
    topo = "> " + musTitulo;
  } else {
    topo = conectado ? "[ ONLINE ]" : "[ OFFLINE ]";
  }
  linhaSobre(topo, 10);

  tela.setFont(GRANDE);
  if (temHora) snprintf(texto, sizeof(texto), "%02d%c%02d", t.tm_hour, t.tm_sec % 2 ? ' ' : ':', t.tm_min);
  else snprintf(texto, sizeof(texto), "--:--");
  // largura fixa: mede com ":" para o numero nao pular
  char molde[8];
  snprintf(molde, sizeof(molde), "%.2s:%.2s", texto, texto + 3);
  int largura = tela.getStrWidth(molde);
  int x = (128 - largura) / 2;
  limpa(x - 4, 13, largura + 8, 37);
  tela.drawFrame(x - 4, 13, largura + 8, 37);
  tela.drawStr(x, 47, texto);
  tela.setFont(LETRA);

  if (temHora) {
    const char *dias[] = {"DOM", "SEG", "TER", "QUA", "QUI", "SEX", "SÁB"};
    snprintf(texto, sizeof(texto), "%s %02d/%02d", dias[t.tm_wday], t.tm_mday, t.tm_mon + 1);
    linhaSobre(texto, 62);
  } else {
    linhaSobre(conectado ? "sincronizando..." : "abra o Gadgetbridge", 62);
  }
  falha();
}

void desenhaMenu() {
  bool cursor = millis() / 400 % 2;
  for (int i = 0; i < 3; i++) {
    int item = primeiro + i;
    int y = i * 21;
    if (item == selecionado) {
      tela.drawFrame(0, y, 122, 19);
      String t = decodifica(itens[item], entrouEm, 15);
      tela.drawStr(4, y + 13, ">");
      tela.drawStr(14, y + 13, t.c_str());
      if (cursor) tela.drawBox(15 + tela.getStrWidth(t.c_str()), y + 4, 5, 10);
    } else {
      tela.drawStr(14, y + 13, itens[item]);
    }
    if (destinos[item] == MENSAGENS && naoLidas > 0) {  // bolinha de mensagem nova
      tela.drawDisc(116, y + 9, 2);
    }
  }
  // Barra de rolagem
  tela.drawVLine(126, 0, 61);
  tela.drawBox(125, primeiro * 61 / total, 3, 3 * 61 / total);
}

void desenhaMensagens() {
  titulo("MENSAGENS");
  if (nAvisos == 0) {
    linha("nenhuma mensagem", 38);
    return;
  }
  int inicio = constrain(avisoSel - 1, 0, max(0, nAvisos - 3));
  for (int i = 0; i < 3 && inicio + i < nAvisos; i++) {
    int k = inicio + i;
    int y = 14 + i * 16;
    String t = avisos[k].app + ": " + avisos[k].titulo;
    if (k == avisoSel) {
      tela.drawBox(0, y, 128, 15);
      tela.setDrawColor(0);
    }
    tela.drawUTF8(3, y + 11, t.c_str());
    tela.setDrawColor(1);
  }
}

void desenhaAviso() {
  if (avisoAberto >= nAvisos) {
    linha("mensagem apagada", 34);
    return;
  }
  Aviso &a = avisos[avisoAberto];
  String cabeca = a.app;
  cabeca.toUpperCase();
  titulo(cabeca.c_str());
  String linhas[16];
  String tudo = a.titulo.length() ? a.titulo + "\n" + a.texto : a.texto;
  int n = quebra(tudo, linhas, 16);
  rolagem = constrain(rolagem, 0, max(0, n - 4));
  for (int i = 0; i < 4 && rolagem + i < n; i++) {
    String l = decodifica(linhas[rolagem + i], entrouEm + i * 120, 12);
    tela.drawUTF8(0, 24 + i * 12, l.c_str());
  }
  if (n > 4) {  // barra de rolagem
    tela.drawVLine(127, 13, 51);
    tela.drawBox(126, 13 + rolagem * 51 / n, 2, max(3, 4 * 51 / n));
  }
}

void desenhaTocando() {
  if (!conectado || !temMusica) {
    titulo("MUSICA");
    linha(conectado ? "nada tocando" : "sem celular", 34);
    linha("Segure OK: voltar", 56);
    return;
  }
  linha(decodifica(musTitulo, entrouEm), 12);
  linha(decodifica(musArtista, entrouEm + 300), 29);
  if (millis() - entrouEm < 3000) {
    linha("Segure OK: voltar", 53);
    return;
  }
  tela.drawTriangle(34, 42, 34, 54, 26, 48);
  tela.drawBox(24, 42, 2, 13);
  if (musTocando) {
    tela.drawBox(59, 42, 4, 13);
    tela.drawBox(66, 42, 4, 13);
  } else {
    tela.drawTriangle(59, 41, 59, 55, 70, 48);
  }
  tela.drawTriangle(94, 42, 94, 54, 102, 48);
  tela.drawBox(102, 42, 2, 13);
}

void desenhaClima() {
  char texto[24];
  titulo(temClima ? climaLocal.c_str() : "CLIMA");
  if (!temClima) {
    linha(conectado ? "sem dados ainda" : "sem celular", 34);
    linha("ative no Gadgetbridge", 52);
    return;
  }
  tela.setFont(MEDIA);
  snprintf(texto, sizeof(texto), "%d", climaTemp);
  int w = tela.getStrWidth(texto);
  tela.drawStr(4, 42, texto);
  tela.setFont(LETRA);
  tela.drawCircle(w + 8, 20, 2);
  tela.drawStr(w + 12, 26, "C");
  snprintf(texto, sizeof(texto), "%d/%d", climaMin, climaMax);
  tela.drawStr(128 - tela.getStrWidth(texto), 26, texto);
  snprintf(texto, sizeof(texto), "umid %d%%", climaUmid);
  tela.drawStr(128 - tela.getStrWidth(texto), 40, texto);
  linha(decodifica(climaTexto, entrouEm), 58);
}

void desenhaAchar() {
  titulo("ACHAR CELULAR");
  if (!conectado) {
    linha("sem celular", 38);
    return;
  }
  if (achandoCelular) {
    int r = millis() / 60 % 24;  // ondas saindo do centro
    for (int k = 0; k < 3; k++) {
      int raio = (r + k * 8) % 24 + 2;
      tela.drawCircle(64, 36, raio);
    }
    linhaSobre("OK: parar", 60);
  } else {
    linha("faz o celular tocar", 32);
    linha("OK: tocar", 52);
  }
}

void desenhaTempo(const char *nome, const char *valor, const char *ajuda) {
  titulo(nome);
  tela.setFont(MEDIA);
  tela.drawStr((128 - tela.getStrWidth(valor)) / 2, 43, valor);
  tela.setFont(LETRA);
  linha(ajuda, 59);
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
  desenhaTempo("CRONOMETRO", valor, cronoRodando ? "OK: parar" : "OK: ir  Desce: zerar");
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
  desenhaTempo("TIMER", valor, ajuda);
}

void desenhaAjustes() {
  char texto[24];
  titulo("AJUSTES");
  for (int i = 0; i < 3; i++) {
    int y = 13 + i * 13;
    if (i == 0) snprintf(texto, sizeof(texto), "Brilho: %s", nomesBrilho[brilho]);
    else if (i == 1) snprintf(texto, sizeof(texto), "Apagar: %s", nomesTempo[apagarTela]);
    else snprintf(texto, sizeof(texto), "Chuva: %s", chuvaLigada ? "ligada" : "desligada");
    if (i == ajuste) {
      tela.drawBox(0, y, 128, 13);
      tela.setDrawColor(0);
    }
    tela.drawStr(6, y + 10, texto);
    tela.setDrawColor(1);
  }
  linha("OK: mudar", 62);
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
  snprintf(texto, sizeof(texto), "BLE  %s", estado);
  tela.drawStr(0, 25, texto);
  snprintf(texto, sizeof(texto), "Hora %s  UTC%+.0f", temHora ? "certa" : "falta", fusoHoras);
  tela.drawStr(0, 36, texto);
  snprintf(texto, sizeof(texto), "Chip %.0f C  RAM %uK", temperatureRead(), (unsigned)(ESP.getFreeHeap() / 1024));
  tela.drawStr(0, 47, texto);
  tela.drawStr(0, 58, nomeBluetooth.c_str());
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

// Tela cheia piscando, com texto por cima (alarme, ligacao, procurado)
void desenhaAlerta(const String &cima, const String &baixo) {
  bool pisca = millis() / 400 % 2;
  if (chuvaLigada) desenhaChuva();
  if (pisca) {
    tela.setDrawColor(2);
    tela.drawBox(0, 0, 128, 64);
    tela.setDrawColor(1);
  }
  linhaSobre(cima, 24);
  linhaSobre(baixo, 44);
}

void desenhaChamada() {
  if (chuvaLigada) desenhaChuva();
  linhaSobre("LIGACAO", 11);
  bool pisca = millis() / 500 % 2;
  limpa(0, 18, 128, 26);
  tela.drawFrame(0, 18, 128, 26);
  if (pisca) tela.drawFrame(2, 20, 124, 22);
  linha(chamadaNome.length() ? chamadaNome : "desconhecido", 35);
  limpa(0, 50, 128, 14);
  tela.drawStr(0, 61, "Sobe:sim");
  tela.drawStr(80, 61, "Desce:nao");
}

// Uma linha da verificacao inicial, digitada como num terminal
void mostraTeste(const char *nome, bool ok, const char *falhou, int y) {
  char texto[24];
  snprintf(texto, sizeof(texto), "> %s", nome);
  for (int i = 1; i <= (int)strlen(texto); i++) {
    tela.setDrawColor(0);
    tela.drawBox(0, y - 9, 128, 11);
    tela.setDrawColor(1);
    String parte = String(texto).substring(0, i);
    tela.drawStr(0, y, parte.c_str());
    tela.drawBox(tela.getStrWidth(parte.c_str()) + 1, y - 8, 5, 9);
    tela.sendBuffer();
    delay(18);
  }
  tela.setDrawColor(0);
  tela.drawBox(0, y - 9, 128, 11);
  tela.setDrawColor(1);
  tela.drawStr(0, y, texto);
  snprintf(texto, sizeof(texto), ok ? "[ OK ]" : "[%s]", falhou);
  tela.drawStr(128 - tela.getStrWidth(texto), y, texto);
  tela.sendBuffer();
  Serial.printf("%-10s %s\n", nome, ok ? "OK" : falhou);
}

void verificaTudo() {
  Serial.println("\n=== Verificando o relogio ===");
  tela.clearBuffer();
  tela.drawStr(0, 10, "WATCH//OS 2.0");
  tela.drawHLine(0, 13, 128);
  tela.sendBuffer();

  Wire.beginTransmission(0x3C);
  bool okTela = Wire.endTransmission() == 0;
  mostraTeste("tela", okTela, "ERRO", 25);
  mostraTeste("memoria", okMemoria, "ERRO", 37);

  int preso = -1;
  for (int i = 0; i < 3; i++) {
    if (digitalRead(botoes[i]) == LOW) preso = i;
  }
  char falhou[16] = "";
  if (preso >= 0) snprintf(falhou, sizeof(falhou), "%s?", nomesBotoes[preso]);
  mostraTeste("botoes", preso < 0, falhou, 49);

  okBluetooth = iniciaBluetooth();
  mostraTeste("bluetooth", okBluetooth, "ERRO", 61);

  bool tudo = okTela && okMemoria && preso < 0 && okBluetooth;
  Serial.println(tudo ? "Tudo certo!" : "Algo falhou, veja acima.");
  Serial.print("Nome Bluetooth: ");
  Serial.println(nomeBluetooth);
  delay(tudo ? 900 : 5000);

  // Entrada: a chuva cai e o sistema se apresenta
  iniciaChuva();
  unsigned long inicio = millis();
  while (millis() - inicio < 1800) {
    tela.clearBuffer();
    desenhaChuva();
    if (millis() - inicio > 600) linhaSobre(decodifica("sistema pronto", inicio + 600, 40), 36);
    tela.sendBuffer();
    delay(15);
  }
}

void desenha() {
  tela.clearBuffer();
  int preso = botaoPreso();
  if (chamando) {
    desenhaChamada();
  } else if (procurado) {
    desenhaAlerta("ACHOU O RELOGIO?", "aperte um botao");
  } else if (alarme) {
    desenhaAlerta("O TEMPO ACABOU!", "aperte um botao");
  } else if (preso >= 0) {
    desenhaPreso(preso);
  } else {
    switch (atual) {
      case RELOGIO:     desenhaRelogio(); break;
      case MENU:        desenhaMenu(); break;
      case MENSAGENS:   desenhaMensagens(); break;
      case AVISO:       desenhaAviso(); break;
      case TOCANDO:     desenhaTocando(); break;
      case CLIMA:       desenhaClima(); break;
      case ACHAR:       desenhaAchar(); break;
      case CRONOMETRO:  desenhaCronometro(); break;
      case TIMER:       desenhaTimer(); break;
      case LANTERNA:    tela.drawBox(0, 0, 128, 64); break;
      case AJUSTES:     desenhaAjustes(); break;
      case DIAGNOSTICO: desenhaDiagnostico(); break;
    }
    if (atual != LANTERNA) barraVoltar();
  }
  tela.sendBuffer();
}

// ==================== Mensagens do celular ====================
void ajustaHora(double utc) {
  struct timeval agora = {};
  agora.tv_sec = (time_t)(utc + fusoHoras * 3600);
  settimeofday(&agora, nullptr);
  temHora = true;
}

int procuraAviso(long id) {
  for (int i = 0; i < nAvisos; i++) {
    if (avisos[i].id == id) return i;
  }
  return -1;
}

void tiraAviso(int k) {
  for (int i = k; i < nAvisos - 1; i++) avisos[i] = avisos[i + 1];
  nAvisos--;
  if (avisoAberto > k) avisoAberto--;
  else if (avisoAberto == k && atual == AVISO) abre(MENSAGENS);
  avisoSel = constrain(avisoSel, 0, max(0, nAvisos - 1));
}

void novoAviso(const String &json) {
  String v, app, titulo, texto;
  long id = campo(json, "id", v) ? atol(v.c_str()) : 0;
  if (!campo(json, "src", app) || app.length() == 0) app = "Aviso";
  if (!campo(json, "title", titulo) || titulo.length() == 0) campo(json, "sender", titulo);
  if (!campo(json, "body", texto) || texto.length() == 0) campo(json, "subject", texto);
  if (texto.length() > 300) texto = texto.substring(0, 300) + "...";
  if (titulo.length() > 60) titulo = titulo.substring(0, 60);

  int k = procuraAviso(id);
  if (k >= 0) tiraAviso(k);
  if (nAvisos == MAX_AVISOS) nAvisos--;
  for (int i = nAvisos; i > 0; i--) avisos[i] = avisos[i - 1];
  avisos[0] = {id, app, titulo, texto};
  nAvisos++;
  naoLidas = min(naoLidas + 1, nAvisos);

  // Abre na hora, a menos que haja algo mais importante na tela
  if (atual != AVISO) antesDoAviso = atual;
  avisoAberto = 0;
  avisoSel = 0;
  abre(AVISO);
  naoLidas = max(0, naoLidas - 1);
  acorda();
}

void trataGB(const String &json) {
  String tipo, v;
  if (!campo(json, "t", tipo)) return;

  if (tipo == "notify") {
    novoAviso(json);
  } else if (tipo == "notify-") {
    if (campo(json, "id", v)) {
      int k = procuraAviso(atol(v.c_str()));
      if (k >= 0) tiraAviso(k);
    }
  } else if (tipo == "call") {
    campo(json, "cmd", v);
    if (v == "incoming") {
      chamando = true;
      chamadaNome = "";
      if (!campo(json, "name", chamadaNome) || chamadaNome.length() == 0) campo(json, "number", chamadaNome);
      acorda();
    } else {
      chamando = false;  // accept, start, end, reject, outgoing...
    }
  } else if (tipo == "musicinfo") {
    if (campo(json, "track", v)) musTitulo = v;
    if (campo(json, "artist", v)) musArtista = v;
    temMusica = true;
  } else if (tipo == "musicstate") {
    if (campo(json, "state", v)) musTocando = v == "play";
    temMusica = true;
  } else if (tipo == "weather") {
    if (campo(json, "temp", v)) climaTemp = lround(atof(v.c_str()) - 273.15);  // vem em Kelvin
    if (campo(json, "lo", v)) climaMin = lround(atof(v.c_str()) - 273.15);
    if (campo(json, "hi", v)) climaMax = lround(atof(v.c_str()) - 273.15);
    if (campo(json, "hum", v)) climaUmid = atoi(v.c_str());
    if (!campo(json, "txt", climaTexto)) climaTexto = "";
    if (!campo(json, "loc", climaLocal) || climaLocal.length() == 0) climaLocal = "CLIMA";
    temClima = true;
  } else if (tipo == "find") {
    procurado = campo(json, "n", v) && v == "true";
    if (procurado) acorda();
  }
}

void processaLinha(String linha) {
  // tira caracteres de controle do console do Espruino (\x10, \x03, \r)
  String limpo;
  for (unsigned i = 0; i < linha.length(); i++) {
    unsigned char c = linha[i];
    if (c >= 0x20 || c == '\t') limpo += (char)c;
  }
  if (limpo.length() == 0) return;
  Serial.print("<- ");
  Serial.println(limpo.substring(0, 120));

  if (reconectou) {  // primeira conversa: diz quem e e a bateria
    reconectou = false;
    envia("{\"t\":\"ver\",\"fw\":\"watch-esp32 2.0\",\"hw\":\"HW-724\"}");
    envia("{\"t\":\"status\",\"bat\":100,\"chg\":1}");
  }

  double valor;
  if (numeroApos(limpo, "setTimeZone(", valor)) {
    fusoHoras = valor;
    memoria.putFloat("fuso", fusoHoras);
  }
  if (numeroApos(limpo, "setTime(", valor)) ajustaHora(valor);

  String json;
  if (extraiGB(limpo, json)) trataGB(json);
}

void leCelular() {
  xSemaphoreTake(trava, portMAX_DELAY);
  String dados = entrada;
  entrada = "";
  xSemaphoreGive(trava);

  static String resto = "";
  resto += dados;
  int fim;
  while ((fim = resto.indexOf('\n')) >= 0) {
    String linha = resto.substring(0, fim);
    resto = resto.substring(fim + 1);
    processaLinha(linha);
  }
  if (resto.length() > 2000) resto = "";  // lixo sem fim de linha
  if (!conectado) {
    resto = "";
    achandoCelular = false;
  }
}

// ==================== Acoes ====================
void trataBotoes(bool subir, bool descer, int ok) {
  if (ok == 2) {  // segurar: volta uma tela
    if (atual == LANTERNA) tela.setContrast(niveis[brilho]);
    if (atual == AVISO) abre(antesDoAviso == AVISO ? RELOGIO : antesDoAviso);
    else if (atual == MENU || atual == RELOGIO) abre(RELOGIO);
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
      if (subir || descer) entrouEm = millis();  // decodifica o item novo
      if (ok) {
        abre(destinos[selecionado]);
        if (atual == LANTERNA) tela.setContrast(255);
        if (atual == MENSAGENS) {
          naoLidas = 0;
          avisoSel = 0;
        }
      }
      break;

    case MENSAGENS:
      if (nAvisos == 0) break;
      if (descer) avisoSel = (avisoSel + 1) % nAvisos;
      if (subir) avisoSel = (avisoSel + nAvisos - 1) % nAvisos;
      if (ok) {
        avisoAberto = avisoSel;
        antesDoAviso = MENSAGENS;
        abre(AVISO);
      }
      break;

    case AVISO:
      if (descer) rolagem++;
      if (subir && rolagem > 0) rolagem--;
      if (ok) abre(antesDoAviso == AVISO ? RELOGIO : antesDoAviso);
      break;

    case TOCANDO:
      if (subir) envia("{\"t\":\"music\",\"n\":\"previous\"}");
      if (descer) envia("{\"t\":\"music\",\"n\":\"next\"}");
      if (ok) {
        envia(musTocando ? "{\"t\":\"music\",\"n\":\"pause\"}" : "{\"t\":\"music\",\"n\":\"play\"}");
        musTocando = !musTocando;  // o celular confirma depois
      }
      break;

    case ACHAR:
      if (ok && conectado) {
        achandoCelular = !achandoCelular;
        envia(achandoCelular ? "{\"t\":\"findPhone\",\"n\":true}" : "{\"t\":\"findPhone\",\"n\":false}");
      }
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
      if (descer) ajuste = (ajuste + 1) % 3;
      if (subir) ajuste = (ajuste + 2) % 3;
      if (ok) {
        if (ajuste == 0) {
          brilho = (brilho + 1) % 3;
          tela.setContrast(niveis[brilho]);
          memoria.putInt("brilho", brilho);
        } else if (ajuste == 1) {
          apagarTela = (apagarTela + 1) % 3;
          memoria.putInt("apagar2", apagarTela);
        } else {
          chuvaLigada = !chuvaLigada;
          memoria.putBool("chuva", chuvaLigada);
        }
      }
      break;

    default:
      break;
  }
}

void setup() {
  Serial.begin(115200);
  for (int pino : botoes) pinMode(pino, INPUT_PULLUP);
  trava = xSemaphoreCreateMutex();
  randomSeed(esp_random());

  okMemoria = memoria.begin("watch");
  brilho = constrain(memoria.getInt("brilho", 1), 0, 2);
  apagarTela = constrain(memoria.getInt("apagar2", 2), 0, 2);  // padrao: nunca apaga
  chuvaLigada = memoria.getBool("chuva", true);
  fusoHoras = memoria.getFloat("fuso", -3);

  Wire.begin(5, 4);  // SDA, SCL
  tela.begin();
  tela.setContrast(niveis[brilho]);
  tela.setFont(LETRA);
  verificaTudo();
  ultimoToque = millis();
}

void loop() {
  static bool ignorar = false;  // ignora o toque que acordou a tela
  leCelular();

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

  // Ligacao: Sobe atende, Desce recusa, OK so silencia o relogio
  if (chamando && !ignorar && (subir || descer || ok)) {
    if (subir) envia("{\"t\":\"call\",\"n\":\"ACCEPT\"}");
    if (descer) envia("{\"t\":\"call\",\"n\":\"REJECT\"}");
    chamando = false;
    ignorar = true;
    acorda();
  }

  if (algum) {
    if (apagada) ignorar = true;
    if (alarme || procurado) {
      alarme = false;
      procurado = false;
      ignorar = true;
    }
    acorda();
  }

  if (ignorar) {
    if (!algum) ignorar = false;
  } else if (subir || descer || ok) {
    trataBotoes(subir, descer, ok);
  }

  bool ocupada = alarme || chamando || procurado || atual == LANTERNA;
  if (!apagada && !ocupada && tempos[apagarTela] > 0 &&
      millis() - ultimoToque > tempos[apagarTela]) {
    apagada = true;
    abre(RELOGIO);
    tela.setPowerSave(1);
  }

  if (!apagada) desenha();
  delay(apagada ? 30 : 10);
}
