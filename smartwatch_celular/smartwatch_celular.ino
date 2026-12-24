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

enum Tela { RELOGIO, MENU, MENSAGENS, AVISO, TOCANDO, NAVEGACAO, CLIMA, ACHAR,
            ALARMES, CRONOMETRO, TIMER, LANTERNA, DEMO, AJUSTES, DIAGNOSTICO };

struct Aviso {
  long id;
  String app, titulo, texto;
};

// Alarme vindo do celular. rep: bits dos dias (seg = 1 ... dom = 64); 0 = uma vez
struct AlarmeCel {
  uint8_t h, m, rep;
  bool on;
};

U8G2_SSD1306_128X64_NONAME_F_HW_I2C tela(U8G2_R0, U8X8_PIN_NONE);
Preferences memoria;

#define LETRA  u8g2_font_6x12_tf
#define CHUVA  u8g2_font_5x7_tr
#define GRANDE u8g2_font_logisoso32_tn
#define MEDIA  u8g2_font_logisoso24_tn
#define NEGRITO u8g2_font_9x15B_tf

const char SIMBOLOS[] = "0123456789ABCDEFXZ$#@%&*+=<>:;|/\\?";
const int NSIMBOLOS = sizeof(SIMBOLOS) - 1;

// ==================== Bluetooth (Nordic UART) ====================
#define UART_SERVICO "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
#define UART_RX      "6e400002-b5a3-f393-e0a9-e50e24dcca9e"  // celular -> relogio
#define UART_TX      "6e400003-b5a3-f393-e0a9-e50e24dcca9e"  // relogio -> celular

BLECharacteristic saida;
volatile bool conectado = false;
bool demoOnline = false;   // a demonstracao finge que o celular esta conectado
time_t horaDemo = 0;       // hora de exemplo quando o relogio ainda nao tem hora
bool online() { return conectado || demoOnline; }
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
  xSemaphoreTake(trava, portMAX_DELAY);
  if (entrada.length() < 4000) entrada += valor;
  xSemaphoreGive(trava);
}

bool iniciaBluetooth() {
  // O Gadgetbridge so reconhece nomes que comecam com "Bangle.js"
  nomeBluetooth = "Bangle.js GVOXX";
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

const char *itens[] = {"Mensagens", "Musica", "Navegacao", "Clima", "Achar celular",
                       "Alarmes", "Cronometro", "Timer", "Lanterna", "Demonstracao",
                       "Ajustes", "Diagnostico"};
const Tela destinos[] = {MENSAGENS, TOCANDO, NAVEGACAO, CLIMA, ACHAR,
                         ALARMES, CRONOMETRO, TIMER, LANTERNA, DEMO, AJUSTES, DIAGNOSTICO};
const int total = 12;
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
int musDur = 0, musPos = 0;      // segundos (0 = desconhecido)
unsigned long musPosEm = 0;      // quando a posicao chegou
int volume = -1;                 // volume do celular, 0 a 100
unsigned long volumeEm = 0;      // quando mudou (mostra a barra por 1,5 s)

// Ligacao
bool chamando = false;
String chamadaNome;

// Clima
bool temClima = false;
int climaTemp = 0, climaMin = 0, climaMax = 0, climaUmid = 0;
String climaTexto, climaLocal;

// Navegacao (OsmAnd e outros apps de rota, pelo Gadgetbridge)
bool navAtiva = false;
String navInstr, navDist, navAcao, navEta;
Tela antesDaNav = RELOGIO;

// Alarmes do celular. rep: bits dos dias (seg = 1, ter = 2 ... dom = 64); 0 = uma vez
const int MAX_ALARMES = 8;
AlarmeCel alarmes[MAX_ALARMES];
int nAlarmes = 0;
bool despertando = false;
int despertouIdx = -1;
long ultimoMinutoTocado = -1;   // evita tocar duas vezes no mesmo minuto
uint8_t jaTocouUmaVez = 0;      // bits: alarmes "uma vez" que ja tocaram
unsigned long despertouEm = 0;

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
  time_t agora = horaDemo ? horaDemo + millis() / 1000 % 60 : time(nullptr);
  bool temHora = ::temHora || horaDemo;
  struct tm t;
  gmtime_r(&agora, &t);

  if (chuvaLigada) desenhaChuva();

  // Topo: timer, musica, mensagens ou conexao
  String topo;
  if (timerRodando) {
    unsigned long s = (timerFim - millis()) / 1000 + 1;
    snprintf(texto, sizeof(texto), "> timer %lu:%02lu", s / 60, s % 60);
    topo = texto;
  } else if (navAtiva) {
    topo = "> " + navDist + " " + navInstr;
  } else if (naoLidas > 0) {
    snprintf(texto, sizeof(texto), "> %d msg nova%s", naoLidas, naoLidas > 1 ? "s" : "");
    topo = texto;
  } else if (temMusica && musTocando && online()) {
    topo = "> " + musTitulo;
  } else {
    topo = online() ? "[ ONLINE ]" : "[ OFFLINE ]";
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
    if (temClima)
      snprintf(texto, sizeof(texto), "%s %02d/%02d  %d°", dias[t.tm_wday], t.tm_mday, t.tm_mon + 1, climaTemp);
    else
      snprintf(texto, sizeof(texto), "%s %02d/%02d", dias[t.tm_wday], t.tm_mday, t.tm_mon + 1);
    linhaSobre(texto, 62);
  } else {
    linhaSobre(online() ? "sincronizando..." : "abra o Gadgetbridge", 62);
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
  desenhaAvisoDe(avisos[avisoAberto]);
}

void desenhaAvisoDe(const Aviso &a) {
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
  if (!online() || !temMusica) {
    titulo("MUSICA");
    linha(online() ? "nada tocando" : "sem celular", 34);
    linha("Segure OK: voltar", 56);
    return;
  }
  linha(decodifica(musTitulo, entrouEm), 12);
  linha(decodifica(musArtista, entrouEm + 300), 29);
  if (musDur > 0) {  // barra de progresso, andando enquanto toca
    long pos = musPos + (musTocando ? (long)(millis() - musPosEm) / 1000 : 0);
    pos = constrain(pos, 0L, (long)musDur);
    tela.drawHLine(8, 35, 112);
    tela.drawBox(8, 34, pos * 112 / musDur, 3);
    tela.drawBox(6 + pos * 112 / musDur, 32, 3, 7);
  }
  if (!demoOnline && millis() - entrouEm < 3000) {
    linha("segure Sobe/Desce=vol", 53);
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
    linha(online() ? "sem dados ainda" : "sem celular", 34);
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
  if (!online()) {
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

// Linha de 3 px de espessura
void linhaGrossa(int x0, int y0, int x1, int y1) {
  for (int d = -1; d <= 1; d++) {
    tela.drawLine(x0 + d, y0, x1 + d, y1);
    tela.drawLine(x0, y0 + d, x1, y1 + d);
  }
}

// Seta saindo de (x, y) no angulo dado (0 = frente, -90 = esquerda, 90 = direita)
void setaAngulo(int x, int y, int graus, int tam) {
  float a = graus * PI / 180.0;
  int x1 = x + sin(a) * tam, y1 = y - cos(a) * tam;
  linhaGrossa(x, y, x1, y1);
  float esq = a - 2.5, dir = a + 2.5;  // pontas da cabeca da seta
  tela.drawTriangle(x1 + sin(a) * 6, y1 - cos(a) * 6,
                    x1 + sin(esq) * 7, y1 - cos(esq) * 7,
                    x1 + sin(dir) * 7, y1 - cos(dir) * 7);
}

// Desenha a manobra centrada em (cx, cy), numa area de uns 50x50
void desenhaSeta(const String &acao, int cx, int cy) {
  if (acao == "finish") {  // bandeira de chegada
    linhaGrossa(cx - 10, cy + 20, cx - 10, cy - 20);
    for (int i = 0; i < 4; i++)
      for (int j = 0; j < 3; j++)
        if ((i + j) % 2 == 0) tela.drawBox(cx - 8 + i * 6, cy - 20 + j * 6, 6, 6);
    tela.drawFrame(cx - 8, cy - 20, 24, 18);
    return;
  }
  if (acao == "offroute") {  // fora da rota
    tela.setFont(MEDIA);
    tela.drawStr(cx - 8, cy + 12, "?");
    tela.setFont(LETRA);
    tela.drawStr(cx - 21, cy + 24, "fora!");
    return;
  }
  if (acao.startsWith("roundabout")) {  // rotatoria: circulo e saida
    tela.drawCircle(cx, cy, 9);
    tela.drawCircle(cx, cy, 8);
    linhaGrossa(cx, cy + 22, cx, cy + 10);
    int graus = acao.endsWith("left") ? -90 : acao.endsWith("right") ? 90
              : acao.endsWith("uturn") ? 180 : 0;
    float a = graus * PI / 180.0;
    setaAngulo(cx + sin(a) * 9, cy - cos(a) * 9, graus, 9);
    return;
  }
  if (acao.startsWith("uturn")) {  // retorno em U
    int lado = acao.endsWith("right") ? 1 : -1;
    int xb = cx + lado * 7, xa = cx - lado * 7;
    linhaGrossa(xb, cy + 20, xb, cy - 6);
    for (int k = 0; k <= 180; k += 15) {  // curva do U
      float a = k * PI / 180.0;
      tela.drawDisc(cx + lado * 7 * cos(a), cy - 6 - 7 * sin(a), 1);
    }
    setaAngulo(xa, cy - 6, 180, 12);
    return;
  }
  int graus = 0;
  if (acao == "left") graus = -90;
  else if (acao == "right") graus = 90;
  else if (acao == "left_slight") graus = -45;
  else if (acao == "right_slight") graus = 45;
  else if (acao == "left_sharp") graus = -135;
  else if (acao == "right_sharp") graus = 135;
  else if (acao == "keep_left") graus = -25;
  else if (acao == "keep_right") graus = 25;
  if (graus == 0) {  // seguir em frente
    setaAngulo(cx, cy + 20, 0, 32);
    return;
  }
  linhaGrossa(cx, cy + 22, cx, cy);  // vem de baixo e vira
  setaAngulo(cx, cy, graus, 16);
}

void desenhaNavegacao() {
  if (!navAtiva) {
    titulo("NAVEGACAO");
    linha("sem rota ativa", 32);
    linha("use o OsmAnd", 50);
    return;
  }
  // instrucao no topo, passando se for longa
  linha(decodifica(navInstr, entrouEm, 15), 10);
  tela.drawHLine(0, 13, 128);
  tela.drawFrame(0, 15, 52, 49);
  desenhaSeta(navAcao, 26, 39);

  tela.setFont(NEGRITO);
  String d = navDist.length() ? navDist : "--";
  tela.drawUTF8(56 + max(0, (72 - (int)tela.getUTF8Width(d.c_str())) / 2), 35, d.c_str());
  tela.setFont(LETRA);
  if (navEta.length()) {
    String eta = "chega " + navEta;
    tela.drawUTF8(56 + max(0, (72 - (int)tela.getUTF8Width(eta.c_str())) / 2), 54, eta.c_str());
  }
}

String horaTexto(int h, int m) {
  char t[8];
  snprintf(t, sizeof(t), "%02d:%02d", h, m);
  return t;
}

// Dias de um alarme: "todo dia", "seg-sex", "uma vez" ou letras dos dias
String diasTexto(uint8_t rep) {
  if (rep == 0) return "uma vez";
  if ((rep & 127) == 127) return "todo dia";
  if ((rep & 127) == 31) return "seg-sex";
  if ((rep & 127) == 96) return "fim de sem.";
  const char *letras = "STQQSSD";  // seg ... dom
  String r;
  for (int i = 0; i < 7; i++) r += (rep & (1 << i)) ? letras[i] : '.';
  return r;
}

void desenhaAlarmes() {
  titulo("ALARMES");
  if (nAlarmes == 0) {
    linha(online() ? "nenhum no celular" : "sem celular", 34);
    linha("crie no Gadgetbridge", 52);
    return;
  }
  rolagem = constrain(rolagem, 0, max(0, nAlarmes - 3));
  for (int i = 0; i < 3 && rolagem + i < nAlarmes; i++) {
    AlarmeCel &a = alarmes[rolagem + i];
    int y = 25 + i * 13;
    String t = horaTexto(a.h, a.m) + " " + diasTexto(a.rep);
    tela.drawUTF8(2, y, t.c_str());
    // chave liga/desliga
    tela.drawRFrame(108, y - 8, 18, 9, 4);
    if (a.on) tela.drawDisc(121, y - 4, 3);
    else tela.drawCircle(112, y - 4, 2);
  }
}

// ==================== Carrossel de cartoes ====================
// Do relogio, Sobe/Desce passam de cartao em cartao (deslizando); OK abre a tela.
const int NCARTOES = 13;
const char *nomesCartoes[NCARTOES] = {"", "MENSAGENS", "MUSICA", "NAVEGACAO", "CLIMA", "ALARMES",
                                      "CRONOMETRO", "TIMER", "ACHAR CELULAR", "LANTERNA",
                                      "DEMONSTRACAO", "AJUSTES", "DIAGNOSTICO"};
const Tela telasCartoes[NCARTOES] = {RELOGIO, MENSAGENS, TOCANDO, NAVEGACAO, CLIMA, ALARMES,
                                     CRONOMETRO, TIMER, ACHAR, LANTERNA, DEMO, AJUSTES, DIAGNOSTICO};
int cartao = 0;                 // 0 = relogio
unsigned long cartaoEm = 0;     // quando chegou no cartao (decodifica o nome)

// Deslizamento: guarda a imagem anterior e mistura com a nova por alguns quadros
uint8_t imagemAntiga[1024];
unsigned long deslizaEm = 0;
int deslizaLado = 0;            // +1: conteudo vai para a esquerda; -1: para a direita
const unsigned long DESLIZA = 230;

void comecaDeslize(int lado) {
  memcpy(imagemAntiga, tela.getBufferPtr(), 1024);  // o ultimo quadro desenhado
  deslizaEm = millis();
  deslizaLado = lado;
}

void aplicaDeslize() {
  unsigned long t = millis() - deslizaEm;
  if (deslizaLado == 0 || t >= DESLIZA) {
    deslizaLado = 0;
    return;
  }
  float p = (float)t / DESLIZA;
  p = 1 - (1 - p) * (1 - p) * (1 - p);  // comeca rapido e freia no fim
  int d = p * 128;                       // quanto ja andou
  uint8_t *buf = tela.getBufferPtr();
  static uint8_t linhaNova[128];
  for (int pag = 0; pag < 8; pag++) {
    uint8_t *nova = buf + pag * 128, *velha = imagemAntiga + pag * 128;
    memcpy(linhaNova, nova, 128);
    for (int x = 0; x < 128; x++) {
      if (deslizaLado > 0) nova[x] = x < 128 - d ? velha[x + d] : linhaNova[x - (128 - d)];
      else nova[x] = x < d ? linhaNova[x + 128 - d] : velha[x - d];
    }
  }
}

void mudaCartao(int passo) {
  comecaDeslize(passo);
  cartao = (cartao + NCARTOES + passo) % NCARTOES;
  cartaoEm = millis();
}

// Corta o texto para caber na largura, com ".." no fim
String corta(String t, int largura) {
  if ((int)tela.getUTF8Width(t.c_str()) <= largura) return t;
  while (t.length() && (int)tela.getUTF8Width((t + "..").c_str()) > largura) {
    int i = t.length() - 1;
    while (i > 0 && ((unsigned char)t[i] & 0xC0) == 0x80) i--;  // nao parte um acento
    t = t.substring(0, i);
  }
  return t + "..";
}

// ---- icones de 28x28, com canto superior esquerdo em (x, y) ----
void iconeNota(int x, int y) {
  tela.drawDisc(x + 6, y + 22, 4);
  tela.drawDisc(x + 20, y + 19, 4);
  tela.drawBox(x + 9, y + 5, 2, 17);
  tela.drawBox(x + 23, y + 2, 2, 17);
  for (int k = 0; k < 3; k++) tela.drawLine(x + 9, y + 5 + k, x + 24, y + 2 + k);
}
void iconeCarta(int x, int y) {
  tela.drawFrame(x + 1, y + 6, 26, 17);
  tela.drawLine(x + 1, y + 6, x + 14, y + 16);
  tela.drawLine(x + 26, y + 6, x + 14, y + 16);
}
void iconeClima(int x, int y) {
  tela.drawDisc(x + 10, y + 10, 5);
  for (int k = 0; k < 8; k++) {
    float a = k * PI / 4;
    tela.drawLine(x + 10 + cos(a) * 7, y + 10 + sin(a) * 7, x + 10 + cos(a) * 9, y + 10 + sin(a) * 9);
  }
  limpa(x + 6, y + 14, 22, 12);
  tela.drawDisc(x + 13, y + 20, 5);
  tela.drawDisc(x + 20, y + 18, 6);
  tela.drawBox(x + 8, y + 20, 18, 6);
}
void iconeSino(int x, int y) {
  tela.drawDisc(x + 14, y + 11, 8, U8G2_DRAW_UPPER_LEFT | U8G2_DRAW_UPPER_RIGHT);
  tela.drawBox(x + 6, y + 11, 17, 8);
  tela.drawBox(x + 3, y + 19, 23, 2);
  tela.drawDisc(x + 14, y + 24, 2);
  tela.drawBox(x + 13, y + 1, 3, 3);
}
void iconeCronometro(int x, int y) {
  tela.drawCircle(x + 14, y + 16, 10);
  tela.drawCircle(x + 14, y + 16, 9);
  tela.drawBox(x + 11, y + 1, 7, 3);
  tela.drawBox(x + 13, y + 3, 3, 3);
  float a = millis() / 600.0;  // ponteiro girando
  tela.drawLine(x + 14, y + 16, x + 14 + sin(a) * 7, y + 16 - cos(a) * 7);
}
void iconeAmpulheta(int x, int y) {
  tela.drawBox(x + 5, y + 2, 18, 2);
  tela.drawBox(x + 5, y + 24, 18, 2);
  tela.drawTriangle(x + 7, y + 4, x + 21, y + 4, x + 14, y + 14);
  tela.drawLine(x + 7, y + 24, x + 14, y + 14);
  tela.drawLine(x + 21, y + 24, x + 14, y + 14);
  tela.drawTriangle(x + 10, y + 24, x + 18, y + 24, x + 14, y + 20);
}
void iconeCelular(int x, int y) {
  tela.drawRFrame(x + 8, y + 2, 12, 24, 2);
  tela.drawHLine(x + 12, y + 22, 4);
  int onda = millis() / 250 % 3;  // ondas saindo
  for (int k = 0; k <= onda; k++) {
    tela.drawCircle(x + 14, y + 14, 14 + k * 3, U8G2_DRAW_UPPER_RIGHT | U8G2_DRAW_LOWER_RIGHT);
  }
  limpa(x + 9, y + 3, 10, 18);
  tela.drawRFrame(x + 8, y + 2, 12, 24, 2);
}
void iconeLampada(int x, int y) {
  tela.drawCircle(x + 14, y + 11, 8);
  tela.drawBox(x + 10, y + 19, 9, 2);
  tela.drawBox(x + 11, y + 22, 7, 2);
  tela.drawLine(x + 14, y + 7, x + 12, y + 15);
  tela.drawLine(x + 14, y + 7, x + 16, y + 15);
}
void iconePlay(int x, int y) {
  tela.drawRFrame(x + 1, y + 3, 26, 22, 3);
  tela.drawTriangle(x + 10, y + 8, x + 10, y + 20, x + 20, y + 14);
}
void iconeEngrenagem(int x, int y) {
  for (int k = 0; k < 8; k++) {
    float a = k * PI / 4 + millis() / 2000.0;
    tela.drawDisc(x + 14 + cos(a) * 10, y + 14 + sin(a) * 10, 2);
  }
  tela.drawDisc(x + 14, y + 14, 9);
  tela.setDrawColor(0);
  tela.drawDisc(x + 14, y + 14, 3);
  tela.setDrawColor(1);
}
void iconeChip(int x, int y) {
  tela.drawFrame(x + 6, y + 6, 16, 16);
  tela.drawBox(x + 10, y + 10, 8, 8);
  for (int k = 0; k < 4; k++) {
    tela.drawVLine(x + 8 + k * 4, y + 2, 4);
    tela.drawVLine(x + 8 + k * 4, y + 22, 4);
    tela.drawHLine(x + 2, y + 8 + k * 4, 4);
    tela.drawHLine(x + 22, y + 8 + k * 4, 4);
  }
}
void iconeSeta(int x, int y) {
  setaAngulo(x + 8, y + 24, 35, 22);
}

// Proximo alarme ligado (indice) ou -1
int proximoAlarme() {
  for (int i = 0; i < nAlarmes; i++) if (alarmes[i].on) return i;
  return -1;
}

void desenhaCartao(int c) {
  char texto[24];
  String grande, pequeno;
  switch (c) {
    case 1:
      snprintf(texto, sizeof(texto), "%d", nAvisos);
      grande = texto;
      pequeno = nAvisos ? avisos[0].app : "nenhuma";
      iconeCarta(4, 18);
      if (naoLidas > 0) tela.drawDisc(31, 20, 3);
      break;
    case 2:
      grande = temMusica && online() ? musTitulo : "--";
      pequeno = temMusica && online() ? musArtista : "nada tocando";
      iconeNota(4, 18);
      break;
    case 3:
      grande = navAtiva ? navDist : "--";
      pequeno = navAtiva ? navInstr : "sem rota";
      iconeSeta(4, 18);
      break;
    case 4:
      if (temClima) snprintf(texto, sizeof(texto), "%d°", climaTemp);
      grande = temClima ? texto : "--";
      pequeno = temClima ? climaTexto : "sem dados";
      iconeClima(4, 18);
      break;
    case 5: {
      int a = proximoAlarme();
      grande = a >= 0 ? horaTexto(alarmes[a].h, alarmes[a].m) : "--:--";
      pequeno = a >= 0 ? diasTexto(alarmes[a].rep) : "nenhum ligado";
      iconeSino(4, 18);
      break;
    }
    case 6: {
      unsigned long ms = cronoSoma + (cronoRodando ? millis() - cronoInicio : 0);
      snprintf(texto, sizeof(texto), "%02lu:%02lu", ms / 60000 % 100, ms / 1000 % 60);
      grande = texto;
      pequeno = cronoRodando ? "rodando" : ms ? "parado" : "OK: abrir";
      iconeCronometro(4, 18);
      break;
    }
    case 7: {
      unsigned long sec = timerRodando ? (timerFim - millis()) / 1000 + 1
                        : timerResta ? timerResta / 1000 + 1 : timerMinutos * 60UL;
      snprintf(texto, sizeof(texto), "%02lu:%02lu", sec / 60, sec % 60);
      grande = texto;
      pequeno = timerRodando ? "rodando" : timerResta ? "pausado" : "OK: abrir";
      iconeAmpulheta(4, 18);
      break;
    }
    case 8:
      grande = online() ? "tocar" : "--";
      pequeno = online() ? "OK: abrir" : "sem celular";
      iconeCelular(4, 18);
      break;
    case 9:
      grande = "luz";
      pequeno = "OK: acender";
      iconeLampada(4, 18);
      break;
    case 10:
      grande = "demo";
      pequeno = "OK: iniciar";
      iconePlay(4, 18);
      break;
    case 11:
      grande = nomesBrilho[brilho];
      pequeno = chuvaLigada ? "chuva ligada" : "chuva desligada";
      iconeEngrenagem(4, 18);
      break;
    case 12:
      grande = !okBluetooth ? "ERRO" : conectado ? "BLE ok" : "BLE --";
      snprintf(texto, sizeof(texto), "RAM %uK", (unsigned)(ESP.getFreeHeap() / 1024));
      pequeno = texto;
      iconeChip(4, 18);
      break;
  }

  // nome no topo, como um prompt
  String nome = String("> ") + nomesCartoes[c];
  tela.drawUTF8(0, 9, decodifica(nome, cartaoEm, 18).c_str());
  tela.drawHLine(0, 12, 128);

  tela.drawVLine(36, 17, 30);
  tela.setFont(NEGRITO);
  tela.drawUTF8(41, 31, corta(grande, 87).c_str());
  tela.setFont(LETRA);
  tela.drawUTF8(41, 45, corta(pequeno, 87).c_str());

  // pontos de pagina
  int x0 = 64 - (NCARTOES - 1) * 7 / 2;
  for (int i = 1; i < NCARTOES; i++) {
    int x = x0 + (i - 1) * 7;
    if (i == c) tela.drawBox(x - 1, 57, 4, 4);
    else tela.drawPixel(x + 1, 59);
  }
}

void desenhaCarrossel() {
  if (cartao == 0) desenhaRelogio();
  else desenhaCartao(cartao);
}

// Barra de volume por cima da tela, quando o volume do celular muda
void desenhaVolume() {
  char texto[8];
  limpa(4, 42, 120, 20);
  tela.drawFrame(4, 42, 120, 20);
  tela.drawStr(9, 56, "VOL");
  tela.drawFrame(32, 48, 64, 8);
  tela.drawBox(34, 50, volume * 60 / 100, 4);
  snprintf(texto, sizeof(texto), "%d%%", volume);
  tela.drawStr(120 - tela.getStrWidth(texto), 56, texto);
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

// ==================== Demonstracao ====================
// Passa sozinha pelas telas com dados de exemplo, para filmar o relogio.
// Desce: proxima cena  Sobe: cena anterior  OK: pausa  Segurar OK: sai.
// Os dados reais sao trocados so durante o desenho e devolvidos logo depois.
const int NCENAS = 11;
// tempo de cada cena (sem contar o cartao de entrada)
const unsigned long DURACAO[NCENAS] = {4500, 5500, 4500, 6500, 5000, 4500, 7000, 4500, 5500, 4500, 5000};
const char *NOMES[NCENAS] = {"", "relogio", "cartoes", "mensagens", "musica", "ligacao",
                             "navegacao", "clima", "alarmes", "cronometro", ""};
const unsigned long CARTAO = 1100;  // cartao "> modulo" antes de cada cena

unsigned long duracaoCena(int c) {
  return DURACAO[c] + (NOMES[c][0] ? CARTAO : 0);
}

// Faixas invertidas espalhadas pela tela
void faixas(int quantas, uint32_t semente) {
  tela.setDrawColor(2);
  for (int k = 0; k < quantas; k++) {
    uint32_t h = mistura(semente, k, 11);
    int y = h % 62, alt = 1 + (h >> 8) % 4;
    int x = (h >> 12) % 40, larg = 60 + (h >> 18) % 68;
    tela.drawBox(x, y, min(128 - x, larg), alt);
  }
  tela.setDrawColor(1);
}
int cena = 0;
unsigned long cenaInicio = 0, pausadaEm = 0;
bool demoPausada = false;

void iniciaDemo() {
  cena = 0;
  cenaInicio = millis();
  demoPausada = false;
  iniciaChuva();
}

void mudaCena(int passo) {
  cena = (cena + NCENAS + passo) % NCENAS;
  cenaInicio = millis();
  demoPausada = false;
}

void desenhaDemo() {
  if (!demoPausada && millis() - cenaInicio > duracaoCena(cena)) mudaCena(1);
  unsigned long agora = demoPausada ? pausadaEm : millis();
  bool temCartao = NOMES[cena][0];

  // Cartao de entrada: chuva, nome do modulo se decodificando e barra de carga
  if (temCartao && agora - cenaInicio < CARTAO) {
    unsigned long c = agora - cenaInicio;
    desenhaChuva();
    String nome = String("> ") + NOMES[cena];
    linhaSobre(decodifica(nome, cenaInicio + 150, 45), 30);
    limpa(22, 40, 84, 10);
    tela.drawFrame(24, 42, 80, 6);
    tela.drawBox(26, 44, min(76UL, c * 76 / (CARTAO - 200)), 2);
    if (c < 120 || c > CARTAO - 120) faixas(6, millis() / 40);  // entra e sai com falha
    return;
  }
  unsigned long base = cenaInicio + (temCartao ? CARTAO : 0);  // inicio do conteudo
  unsigned long t = agora - base;                               // tempo dentro da cena

  unsigned long entrouReal = entrouEm;
  int rolagemReal = rolagem, selReal = selecionado, primReal = primeiro;
  entrouEm = base;
  demoOnline = true;

  switch (cena) {
    case 0:  // abertura
      desenhaChuva();
      if (t > 400) linhaSobre(decodifica("WATCH//OS 2.0", base + 400, 70), 27);
      if (t > 1800) linhaSobre(decodifica("smartwatch ESP32", base + 1800, 45), 45);
      break;

    case 1:  // relogio com a chuva
      horaDemo = temHora ? 0 : 1798107000;  // 10:10 se ainda nao houver hora
      desenhaRelogio();
      horaDemo = 0;
      break;

    case 2: {  // cartoes passando sozinhos
      int passo = t / 650;
      int c = 1 + passo % (NCARTOES - 1);
      unsigned long cartaoReal = cartaoEm;
      cartaoEm = base + passo * 650;
      desenhaCartao(c);
      cartaoEm = cartaoReal;
      break;
    }

    case 3: {  // notificacao
      Aviso a = {1, "WhatsApp", "Ana",
                 "Bora testar o relógio hoje? Ele já mostra mensagens, música, rotas e até o clima!"};
      rolagem = t > 3800 ? 2 : 0;
      if (t > 3800) entrouEm = base + 3800;
      desenhaAvisoDe(a);
      break;
    }

    case 4: {  // musica
      String tit = musTitulo, art = musArtista;
      bool toc = musTocando, tem = temMusica;
      musTitulo = "Neon Rain";
      musArtista = "Synth Kids";
      musTocando = (t / 1600) % 3 != 2;  // pausa e volta
      temMusica = true;
      int du = musDur, po = musPos;
      unsigned long pe = musPosEm;
      musDur = 214; musPos = 61 + t / 1000; musPosEm = millis();
      desenhaTocando();
      musTitulo = tit; musArtista = art; musTocando = toc; temMusica = tem;
      musDur = du; musPos = po; musPosEm = pe;
      break;
    }

    case 5: {  // ligacao
      String nome = chamadaNome;
      chamadaNome = "Mãe";
      desenhaChamada();
      chamadaNome = nome;
      break;
    }

    case 6: {  // navegacao: quatro manobras
      const char *acoes[] = {"right", "roundabout_right", "left_slight", "finish"};
      const char *instr[] = {"Vire à direita na Av. Paulista", "Na rotatória, pegue a 2ª saída",
                             "Mantenha à esquerda", "Você chegou!"};
      const char *dist[] = {"350m", "120m", "60m", "0m"};
      int k = min(3, (int)(t / 1750));
      bool at = navAtiva;
      String i0 = navInstr, d0 = navDist, a0 = navAcao, e0 = navEta;
      navAtiva = true;
      navInstr = instr[k]; navDist = dist[k]; navAcao = acoes[k]; navEta = "18:42";
      entrouEm = base + k * 1750;
      desenhaNavegacao();
      navAtiva = at; navInstr = i0; navDist = d0; navAcao = a0; navEta = e0;
      break;
    }

    case 7: {  // clima
      bool tem = temClima;
      int t0 = climaTemp, mi = climaMin, ma = climaMax, um = climaUmid;
      String tx = climaTexto, lo = climaLocal;
      temClima = true;
      climaTemp = 27; climaMin = 19; climaMax = 29; climaUmid = 65;
      climaTexto = "Parcialmente nublado";
      climaLocal = "SÃO PAULO";
      desenhaClima();
      temClima = tem; climaTemp = t0; climaMin = mi; climaMax = ma; climaUmid = um;
      climaTexto = tx; climaLocal = lo;
      break;
    }

    case 8:  // alarmes e o despertador tocando
      if (t < 2600) {
        AlarmeCel guardados[MAX_ALARMES];
        int n = nAlarmes;
        memcpy(guardados, alarmes, sizeof(alarmes));
        alarmes[0] = {6, 30, 31, true};
        alarmes[1] = {9, 0, 96, false};
        alarmes[2] = {22, 15, 127, true};
        nAlarmes = 3;
        rolagem = 0;
        desenhaAlarmes();
        memcpy(alarmes, guardados, sizeof(alarmes));
        nAlarmes = n;
      } else {
        desenhaAlerta("ALARME 06:30", "aperte um botao");
      }
      break;

    case 9: {  // cronometro correndo
      bool ro = cronoRodando;
      unsigned long ini = cronoInicio, soma = cronoSoma;
      cronoRodando = true;
      cronoInicio = base - 83000;  // comeca em 01:23
      cronoSoma = 0;
      desenhaCronometro();
      cronoRodando = ro; cronoInicio = ini; cronoSoma = soma;
      break;
    }

    case 10:  // encerramento
      desenhaChuva();
      if (t > 300) linhaSobre(decodifica("feito com ESP32", base + 300, 55), 27);
      if (t > 1600) linhaSobre(decodifica("+ Gadgetbridge", base + 1600, 55), 45);
      break;
  }

  // Falhas: de vez em quando uma faixa passa; no fim da cena a tela se desfaz
  if (!demoPausada) {
    uint32_t sorte = mistura(millis() / 70, cena, 5);
    if (sorte % 23 == 0) faixas(1 + sorte % 2, millis() / 70);
    long resta = (long)duracaoCena(cena) - (long)(millis() - cenaInicio);
    if (resta < 320 && NOMES[cena][0]) faixas((320 - resta) / 22, millis() / 35);
  }

  if (demoPausada) {  // sinal de pausa no canto
    limpa(117, 52, 11, 12);
    tela.drawBox(119, 54, 3, 8);
    tela.drawBox(124, 54, 3, 8);
  }

  demoOnline = false;
  entrouEm = entrouReal;
  rolagem = rolagemReal;
  selecionado = selReal;
  primeiro = primReal;
}

void desenha() {
  tela.clearBuffer();
  int preso = botaoPreso();
  if (atual == DEMO && !chamando && !procurado && !despertando && !alarme) {
    desenhaDemo();
  } else if (chamando) {
    desenhaChamada();
  } else if (procurado) {
    desenhaAlerta("ACHOU O RELOGIO?", "aperte um botao");
  } else if (despertando) {
    String h = despertouIdx >= 0 ? horaTexto(alarmes[despertouIdx].h, alarmes[despertouIdx].m) : "";
    desenhaAlerta("ALARME " + h, "aperte um botao");
  } else if (alarme) {
    desenhaAlerta("O TEMPO ACABOU!", "aperte um botao");
  } else if (preso >= 0) {
    desenhaPreso(preso);
  } else {
    switch (atual) {
      case RELOGIO:     desenhaCarrossel(); break;
      case MENU:        desenhaMenu(); break;
      case MENSAGENS:   desenhaMensagens(); break;
      case AVISO:       desenhaAviso(); break;
      case TOCANDO:     desenhaTocando(); break;
      case NAVEGACAO:   desenhaNavegacao(); break;
      case ALARMES:     desenhaAlarmes(); break;
      case CLIMA:       desenhaClima(); break;
      case ACHAR:       desenhaAchar(); break;
      case CRONOMETRO:  desenhaCronometro(); break;
      case TIMER:       desenhaTimer(); break;
      case LANTERNA:    tela.drawBox(0, 0, 128, 64); break;
      case AJUSTES:     desenhaAjustes(); break;
      case DIAGNOSTICO: desenhaDiagnostico(); break;
    }
    if (atual != LANTERNA) barraVoltar();
    if (volume >= 0 && millis() - volumeEm < 1500) desenhaVolume();
    if (atual != RELOGIO && atual != LANTERNA && millis() - entrouEm < 90) faixas(5, millis() / 30);
  }
  aplicaDeslize();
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

  if (atual == DEMO) return;  // guarda sem interromper a demonstracao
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
    if (campo(json, "track", v)) {
      if (v != musTitulo) {  // faixa nova: posicao volta ao inicio
        musPos = 0;
        musPosEm = millis();
      }
      musTitulo = v;
    }
    if (campo(json, "artist", v)) musArtista = v;
    musDur = campo(json, "dur", v) ? atoi(v.c_str()) : 0;
    temMusica = true;
  } else if (tipo == "musicstate") {
    if (campo(json, "state", v)) musTocando = v == "play";
    if (campo(json, "position", v)) {
      musPos = atoi(v.c_str());
      musPosEm = millis();
    }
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
  } else if (tipo == "nav") {
    String instr, dist, acao, eta;
    campo(json, "instr", instr);
    campo(json, "action", acao);
    campo(json, "eta", eta);
    if (campo(json, "distance", dist) && dist.length() && isDigit(dist[dist.length() - 1])) {
      dist += "m";  // veio so o numero, em metros
    }
    bool tinha = navAtiva;
    navAtiva = instr.length() || acao.length() || dist.length();
    if (navAtiva) {
      bool manobraNova = acao != navAcao || instr != navInstr;
      navInstr = instr;
      navDist = dist;
      navAcao = acao;
      navEta = eta;
      if (!tinha && atual != DEMO) {  // rota comecou: abre a tela
        if (atual != NAVEGACAO) antesDaNav = atual;
        abre(NAVEGACAO);
        acorda();
      } else if (manobraNova && atual == NAVEGACAO) {
        entrouEm = millis();  // decodifica a instrucao nova
        acorda();
      }
    } else if (tinha && atual == NAVEGACAO) {  // rota acabou
      abre(antesDaNav == NAVEGACAO ? RELOGIO : antesDaNav);
    }
  } else if (tipo == "alarm") {
    String lista, item;
    nAlarmes = 0;
    jaTocouUmaVez = 0;
    if (campo(json, "d", lista)) {
      for (int k = 0; nAlarmes < MAX_ALARMES && itemLista(lista, k, item); k++) {
        AlarmeCel a;
        a.h = campo(item, "h", v) ? atoi(v.c_str()) % 24 : 0;
        a.m = campo(item, "m", v) ? atoi(v.c_str()) % 60 : 0;
        a.rep = campo(item, "rep", v) ? atoi(v.c_str()) & 127 : 0;
        a.on = !campo(item, "on", v) || !(v == "false" || v == "0");  // sem "on" = ligado
        alarmes[nAlarmes++] = a;
      }
    }
    Serial.printf("[alarme] %d recebidos do celular\n", nAlarmes);
  } else if (tipo == "audio") {  // volume do celular mudou
    if (campo(json, "v", v)) {
      volume = constrain((int)lround(atof(v.c_str())), 0, 100);
      volumeEm = millis();
    }
  } else if (tipo == "relogio") {  // controle remoto pelo celular
    trataRemoto(json);
  } else if (tipo == "is_gps_active") {
    envia("{\"t\":\"gps_power\",\"status\":false}");  // o relogio nao usa GPS
  } else if (tipo == "actfetch") {
    // nao ha dados de atividade: comeca e termina a busca sem nada
    envia("{\"t\":\"actfetch\",\"state\":\"start\"}");
    envia("{\"t\":\"actfetch\",\"state\":\"end\",\"count\":0}");
  } else if (tipo == "listRecs") {
    envia("{\"t\":\"actTrksList\",\"list\":[]}");  // nenhuma gravacao de percurso
  }
}

// Confere os alarmes do celular uma vez por segundo
void confereAlarmes() {
  static unsigned long antes = 0;
  if (!temHora || millis() - antes < 1000) return;
  antes = millis();
  time_t agora = time(nullptr);
  struct tm t;
  gmtime_r(&agora, &t);
  long minuto = agora / 60;
  if (minuto == ultimoMinutoTocado) return;
  uint8_t hoje = t.tm_wday == 0 ? 64 : 1 << (t.tm_wday - 1);  // seg = 1 ... dom = 64
  for (int i = 0; i < nAlarmes; i++) {
    AlarmeCel &a = alarmes[i];
    if (!a.on || a.h != t.tm_hour || a.m != t.tm_min) continue;
    if (a.rep == 0 ? (jaTocouUmaVez & (1 << i)) : !(a.rep & hoje)) continue;
    if (a.rep == 0) jaTocouUmaVez |= 1 << i;
    ultimoMinutoTocado = minuto;
    despertando = true;
    despertouIdx = i;
    despertouEm = millis();
    acorda();
    Serial.printf("[alarme] tocando %02d:%02d\n", a.h, a.m);
    return;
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

// Linhas que chegam pela serial (Serial Monitor ou script) sao tratadas como se
// viessem do celular. Ex.: GB({"t":"notify","id":5,"src":"Teste","body":"Oi"})
// Linhas comecando com ">" sao enviadas ao celular. Ex.: >{"t":"music","n":"volumeup"}
void leSerial() {
  static String linha = "";
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (linha.length()) {
        Serial.print("[serial] ");
        Serial.println(linha.substring(0, 80));
        if (linha[0] == '>') envia(linha.substring(1));  // ">{...}" vai direto ao celular
        else processaLinha(linha);
      }
      linha = "";
    } else if (linha.length() < 1500) {
      linha += c;
    }
  }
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
// Tela Musica: toque curto em Sobe/Desce troca a faixa (ao soltar);
// segurar muda o volume, repetindo enquanto estiver apertado.
const unsigned long SEGURAR_VOLUME = 450, REPETIR_VOLUME = 220;

void botoesMusica(bool agir) {
  static bool estava[2] = {false, false};
  static bool mudouVolume[2] = {false, false};
  static unsigned long desde[2] = {0, 0}, ultimo[2] = {0, 0};
  for (int i = 0; i < 2; i++) {  // 0 = Sobe, 1 = Desce
    bool agora = antes[i];
    if (agora && !estava[i]) {
      desde[i] = millis();
      mudouVolume[i] = false;
    }
    if (agir && agora && millis() - desde[i] > SEGURAR_VOLUME && millis() - ultimo[i] > REPETIR_VOLUME) {
      ultimo[i] = millis();
      mudouVolume[i] = true;
      envia(i == 0 ? "{\"t\":\"music\",\"n\":\"volumeup\"}" : "{\"t\":\"music\",\"n\":\"volumedown\"}");
      if (volume >= 0) volume = constrain(volume + (i == 0 ? 7 : -7), 0, 100);  // o celular corrige depois
      volumeEm = millis();
    }
    if (agir && !agora && estava[i] && !mudouVolume[i]) {
      envia(i == 0 ? "{\"t\":\"music\",\"n\":\"previous\"}" : "{\"t\":\"music\",\"n\":\"next\"}");
    }
    estava[i] = agora;
  }
}

void trataBotoes(bool subir, bool descer, int ok) {
  if (atual == DEMO) {
    if (ok == 2) {
      abre(RELOGIO);
      return;
    }
    if (descer) mudaCena(1);
    if (subir) mudaCena(-1);
    if (ok == 1) {
      if (demoPausada) cenaInicio += millis() - pausadaEm;  // continua de onde parou
      else pausadaEm = millis();
      demoPausada = !demoPausada;
    }
    return;
  }
  if (ok == 2) {  // segurar: volta para o cartao (ou do cartao para o relogio)
    if (atual == LANTERNA) tela.setContrast(niveis[brilho]);
    if (atual == AVISO && antesDoAviso != AVISO && antesDoAviso != RELOGIO) {
      abre(antesDoAviso);
    } else if (atual == RELOGIO) {
      if (cartao != 0) {
        comecaDeslize(-1);
        cartao = 0;
      }
    } else {
      abre(RELOGIO);
    }
    return;
  }

  switch (atual) {
    case RELOGIO:  // carrossel
      if (descer) mudaCartao(1);
      if (subir) mudaCartao(-1);
      if (ok == 1 && cartao != 0) {
        Tela destino = telasCartoes[cartao];
        abre(destino);
        if (destino == LANTERNA) tela.setContrast(255);
        if (destino == DEMO) iniciaDemo();
        if (destino == MENSAGENS) {
          naoLidas = 0;
          avisoSel = 0;
        }
      }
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
        if (atual == DEMO) iniciaDemo();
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

    case TOCANDO:  // Sobe/Desce ficam em botoesMusica(): toque troca a faixa, segurar muda o volume
      if (ok) {
        envia(musTocando ? "{\"t\":\"music\",\"n\":\"pause\"}" : "{\"t\":\"music\",\"n\":\"play\"}");
        musTocando = !musTocando;  // o celular confirma depois
      }
      break;

    case ALARMES:
      if (descer) rolagem++;
      if (subir && rolagem > 0) rolagem--;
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

// ==================== Controle remoto ====================
// Comandos vindos do celular (app de automacao -> "Permitir intents" do Gadgetbridge):
//   GB({"t":"relogio","cmd":"botao","b":"sobe"})   b: sobe, desce, ok, voltar, vol+, vol-
//   GB({"t":"relogio","cmd":"tela","v":"musica"})  v: relogio, menu, mensagens, musica,
//        navegacao, clima, achar, alarmes, cronometro, timer, lanterna, demo, ajustes, diagnostico
//   GB({"t":"relogio","cmd":"brilho","v":"2"})     0 baixo, 1 medio, 2 alto
//   GB({"t":"relogio","cmd":"chuva","v":"liga"})   liga, desliga ou troca
//   GB({"t":"relogio","cmd":"mensagem","title":"Oi","body":"texto"})
const char *nomesTelas[] = {"relogio", "menu", "mensagens", "musica", "navegacao", "clima",
                            "achar", "alarmes", "cronometro", "timer", "lanterna", "demo",
                            "ajustes", "diagnostico"};
const Tela telasRemotas[] = {RELOGIO, MENU, MENSAGENS, TOCANDO, NAVEGACAO, CLIMA,
                             ACHAR, ALARMES, CRONOMETRO, TIMER, LANTERNA, DEMO,
                             AJUSTES, DIAGNOSTICO};

void abreRemoto(Tela nova) {
  if (atual == LANTERNA && nova != LANTERNA) tela.setContrast(niveis[brilho]);
  abre(nova);
  if (nova == LANTERNA) tela.setContrast(255);
  if (nova == DEMO) iniciaDemo();
  if (nova == MENSAGENS) {
    naoLidas = 0;
    avisoSel = 0;
  }
}

void trataRemoto(const String &json) {
  String cmd, v;
  campo(json, "cmd", cmd);
  acorda();
  Serial.printf("[remoto] %s\n", cmd.c_str());

  if (cmd == "botao") {
    campo(json, "b", v);
    bool sobe = v == "sobe", desce = v == "desce";
    int ok = v == "ok" ? 1 : v == "voltar" ? 2 : 0;
    // alertas primeiro, como nos botoes fisicos
    if (chamando) {
      if (sobe) envia("{\"t\":\"call\",\"n\":\"ACCEPT\"}");
      if (desce) envia("{\"t\":\"call\",\"n\":\"REJECT\"}");
      chamando = false;
      return;
    }
    if (alarme || procurado || despertando) {
      alarme = procurado = despertando = false;
      return;
    }
    if (v == "vol+" || v == "vol-") {
      envia(v == "vol+" ? "{\"t\":\"music\",\"n\":\"volumeup\"}" : "{\"t\":\"music\",\"n\":\"volumedown\"}");
      if (volume >= 0) volume = constrain(volume + (v == "vol+" ? 7 : -7), 0, 100);
      volumeEm = millis();
      return;
    }
    if (atual == TOCANDO && (sobe || desce)) {  // nos botoes fisicos isso e feito ao soltar
      envia(sobe ? "{\"t\":\"music\",\"n\":\"previous\"}" : "{\"t\":\"music\",\"n\":\"next\"}");
      return;
    }
    if (sobe || desce || ok) trataBotoes(sobe, desce, ok);

  } else if (cmd == "tela") {
    campo(json, "v", v);
    for (unsigned i = 0; i < sizeof(nomesTelas) / sizeof(nomesTelas[0]); i++) {
      if (v == nomesTelas[i]) {
        abreRemoto(telasRemotas[i]);
        return;
      }
    }

  } else if (cmd == "brilho") {
    if (campo(json, "v", v)) {
      brilho = constrain(atoi(v.c_str()), 0, 2);
      if (atual != LANTERNA) tela.setContrast(niveis[brilho]);
      memoria.putInt("brilho", brilho);
    }

  } else if (cmd == "chuva") {
    campo(json, "v", v);
    chuvaLigada = v == "liga" ? true : v == "desliga" ? false : !chuvaLigada;
    memoria.putBool("chuva", chuvaLigada);

  } else if (cmd == "mensagem") {  // usa os mesmos campos de uma notificacao
    novoAviso(json);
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
  leSerial();

  bool subir = apertou(0);
  bool descer = apertou(1);
  int ok = leOk();
  bool algum = antes[0] || antes[1] || antes[2];
  for (int i = 0; i < 3; i++) {
    if (!antes[i]) apertadoDesde[i] = 0;
    else if (!apertadoDesde[i]) apertadoDesde[i] = millis();
    if (antes[i] && atual == DIAGNOSTICO) visto[i] = true;
  }

  confereAlarmes();
  if (despertando && millis() - despertouEm > 180000UL) despertando = false;  // para sozinho em 3 min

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
    if (alarme || procurado || despertando) {
      alarme = false;
      procurado = false;
      despertando = false;
      ignorar = true;
    }
    acorda();
  }

  bool podeAgir = !ignorar && !chamando && !procurado && !alarme && !despertando;
  botoesMusica(podeAgir && atual == TOCANDO);
  if (ignorar) {
    if (!algum) ignorar = false;
  } else if (subir || descer || ok) {
    trataBotoes(subir, descer, ok);
  }

  bool ocupada = alarme || chamando || procurado || despertando || atual == LANTERNA || atual == DEMO;
  if (!apagada && !ocupada && tempos[apagarTela] > 0 &&
      millis() - ultimoToque > tempos[apagarTela]) {
    apagada = true;
    abre(RELOGIO);
    cartao = 0;
    tela.setPowerSave(1);
  }

  if (!apagada) desenha();
  delay(apagada ? 30 : 10);
}
