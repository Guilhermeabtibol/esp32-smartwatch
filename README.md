# Smartwatch caseiro com ESP32

Relógio feito com uma placa ESP32 com tela OLED. Ele se liga ao celular Android pelo **Gadgetbridge**, fingindo ser um relógio Bangle.js. O visual imita o filme Matrix: chuva de letras, textos que se "decodificam" e falhas na imagem.

Há duas versões:

| Pasta | O que é | Liga com |
|---|---|---|
| `smartwatch_celular/` | **Versão atual.** Carrossel de cartões, visual matrix e Gadgetbridge. | Celular (Gadgetbridge) |
| `smartwatchv1/` + `relogio.py` | Primeira versão: hora e música vindas do notebook. | Notebook (Python + BLE) |

---

## 1. Hardware

**Placa:** HW-724 (ESP32-WROOM-32, OLED 0,96" embutido, micro USB, CP2102). É igual à WeMos LOLIN32 OLED.

| Item | Pino |
|---|---|
| Tela SSD1306 128x64 (I2C, `0x3C`) | SDA = **5**, SCL = **4** (já ligados na placa) |
| Botão **Sobe** | **15** |
| Botão **Desce** | **13** |
| Botão **OK** | **14** |

Cada botão vai **do pino ao GND**, sem resistor. O código usa `INPUT_PULLUP`, então apertado = LOW.

```
GPIO 15 ──[ Sobe  ]──┐
GPIO 13 ──[ Desce ]──┼── GND
GPIO 14 ──[ OK    ]──┘
```

**Cuidados**
- Não use os pinos SD1, CM, SO e CL (são da memória flash) nem os pinos 4 e 5 (são da tela).
- Na protoboard, **nunca** encaixe a fileira de pinos da placa nos trilhos de alimentação (+/−), porque isso põe todos os pinos em curto. Use o trilho azul só para levar o GND aos botões.
- Botão de 4 pernas: as pernas do mesmo lado comprido já são ligadas entre si. Use pernas **em diagonal** para garantir.
- Botão que falha quase sempre é mau contato na protoboard. Aperte os jumpers ou troque o furo.
- A placa **não tem conector de bateria nem carregador**.

### Próxima etapa: tirar da protoboard e usar bateria

- Placa perfurada com barras de pinos fêmea (a placa encaixa e sai), 3 botões e fio fino.
- Bateria LiPo de 3,7 V → módulo **TP4056 com proteção (DW01)** → chave liga/desliga → regulador LDO de 3,3 V (HT7333 ou MCP1700, com 2 capacitores de 10 µF) → pinos **3V3** e **GND**.
- **Não** ligue a bateria no pino 5V: o regulador da placa (AMS1117) precisa de mais tensão.
- **Não** ligue a bateria direto na placa sem conferir o módulo.
- Desligue a chave da bateria antes de ligar o USB.

---

## 2. Programas necessários (notebook Fedora)

- **Arduino IDE 2** (Flatpak), com o pacote de placas **esp32 da Espressif, versão 4.0.0**.
- Biblioteca **U8g2** (pelo gerenciador de bibliotecas). `BLE` e `Preferences` já vêm no pacote esp32.
- Usuário no grupo `dialout`. A placa aparece em `/dev/ttyUSB0`.

### Gravar na placa pela IDE

1. Abra `smartwatch_celular/smartwatch_celular.ino`. O nome da pasta e o do `.ino` precisam ser iguais.
2. Em **Ferramentas → Placa**, escolha **ESP32 Dev Module**.
3. Em **Ferramentas → Partition Scheme**, escolha **Huge APP (3MB No OTA)**, porque o código usa cerca de 93% do espaço padrão.
4. Em **Ferramentas → Porta**, escolha `/dev/ttyUSB0`.
5. Clique em **Carregar** (seta →).
6. Se a tela continuar mostrando a imagem antiga, tire o USB e ligue de novo.

### Gravar pelo terminal (sem abrir a IDE)

```bash
ACLI=$(ls /var/lib/flatpak/app/cc.arduino.IDE2/x86_64/stable/*/files/arduino-ide/resources/app/lib/backend/resources/arduino-cli)
$ACLI compile --fqbn esp32:esp32:esp32:PartitionScheme=huge_app smartwatch_celular
$ACLI upload  --fqbn esp32:esp32:esp32:PartitionScheme=huge_app -p /dev/ttyUSB0 smartwatch_celular
```

Para ver os logs do Bluetooth em detalhe, use `esp32:esp32:esp32:DebugLevel=debug,PartitionScheme=huge_app`.

---

## 3. Ligar ao celular (Galaxy S23 Ultra)

1. Instale o **Gadgetbridge do F-Droid** (APK em f-droid.org). O "Bangle.js Gadgetbridge" da Play Store não aparece para o S23. Para instalar o APK, desligue antes o **Bloqueador automático** da Samsung (Configurações → Segurança e privacidade).
2. Ligue o relógio. Ele anuncia pelo Bluetooth como **`Bangle.js GVOXX`**.
   - O nome **precisa** começar com "Bangle.js", senão o Gadgetbridge não reconhece o relógio.
3. No Gadgetbridge, toque em **+**, escolha `Bangle.js GVOXX` e pareie. **Não** pareie pelas configurações de Bluetooth do Android.
4. Quando conectar, o relógio recebe a hora e mostra **ONLINE**.
5. No Android, em Configurações → Aplicativos → Gadgetbridge → Bateria, escolha **Sem restrições**. Também tire o app da lista de "apps em suspensão". Assim a conexão não cai.
6. No Gadgetbridge, dê acesso às notificações e escolha os apps que podem mandar avisos.

Se o relógio estiver conectado no notebook, o celular não consegue conectar. Para soltar o notebook: `bluetoothctl disconnect <MAC>`.

---

## 4. Como usar o relógio

### Botões

| Botão | No carrossel | Dentro de uma tela |
|---|---|---|
| **Sobe / Desce** | Passa para o cartão anterior ou o próximo (com animação de deslizar) | Depende da tela |
| **OK** (toque) | Abre a tela do cartão | Ação da tela |
| **OK** (segurar 0,6 s) | Volta ao mostrador | Volta ao carrossel |

### Cartões do carrossel (como na Xiaomi Band)

0. **Mostrador**: hora grande, data, temperatura e status no topo (timer, navegação, mensagem nova, música ou ONLINE/OFFLINE).
1. **Mensagens**: últimas 6 notificações.
2. **Música**: título, artista e barra de progresso.
   - Toque em Sobe/Desce: música anterior/próxima.
   - Segure Sobe/Desce: aumenta/diminui o volume.
   - OK: tocar/pausar.
3. **Navegação**: setas de direção vindas do app de mapas (ex.: OsmAnd).
4. **Clima**: só funciona se houver um app de clima mandando dados ao Gadgetbridge (ex.: Breezy Weather).
5. **Alarmes**: alarmes criados no Gadgetbridge, que tocam no relógio.
6. **Cronômetro**.
7. **Timer**.
8. **Achar celular**: faz o celular tocar.
9. **Lanterna**: tela toda branca com brilho máximo.
10. **Demonstração**: o relógio se apresenta sozinho, bom para gravar vídeo.
   - Sobe/Desce troca a cena, OK pausa, segurar OK sai.
11. **Ajustes**: brilho, apagar tela (padrão: nunca) e chuva matrix. Ficam salvos na memória.
12. **Diagnóstico**: memória, Bluetooth, MTU, tempo ligado e temperatura do chip (esse valor é impreciso).

### Ligação recebida

Sobe = atender, Desce = recusar, OK = silenciar.

### Ao ligar

O relógio testa a tela, a memória, os botões e o Bluetooth. Botão apertado por 8 s mostra o aviso de "botão preso".

**O relógio perde a hora quando fica sem energia.** Ela volta quando o celular conecta.

---

## 5. Controle remoto pelo celular

O Gadgetbridge pode repassar comandos ao relógio. No Gadgetbridge, nos ajustes do dispositivo Bangle.js, ligue **Permitir intents** (Allow Intents). Depois, apps como **Tasker** ou **MacroDroid** podem mandar um *broadcast intent*:

- **Ação:** `com.banglejs.uart.tx`
- **Extra:** `line` com um dos textos abaixo

```
GB({"t":"relogio","cmd":"botao","b":"desce"})      b: sobe, desce, ok, voltar, vol+, vol-
GB({"t":"relogio","cmd":"tela","v":"musica"})      v: relogio, menu, mensagens, musica, navegacao,
                                                      clima, achar, alarmes, cronometro, timer,
                                                      lanterna, demo, ajustes, diagnostico
GB({"t":"relogio","cmd":"brilho","v":"2"})         0 baixo, 1 médio, 2 alto
GB({"t":"relogio","cmd":"chuva","v":"troca"})      liga, desliga ou troca
GB({"t":"relogio","cmd":"mensagem","title":"Oi","body":"texto"})
```

Pelo computador, com o celular no USB e a depuração USB ligada:

```bash
adb shell am broadcast -a com.banglejs.uart.tx --es line 'GB({"t":"relogio","cmd":"tela","v":"musica"})'
```

---

## 6. Testar sem o celular (console serial)

Abra o **Monitor Serial** da IDE a **115200**. Cada linha enviada é tratada como se viesse do celular:

```
GB({"t":"notify","id":5,"src":"Teste","title":"Oi","body":"Mensagem de teste"})
GB({"t":"call","cmd":"incoming","name":"Fulano","number":"123"})
GB({"t":"musicinfo","artist":"Banda","track":"Música","dur":200})
GB({"t":"musicstate","state":"play","position":30})
GB({"t":"weather","temp":300,"txt":"Sol","loc":"Cidade"})
GB({"t":"relogio","cmd":"botao","b":"desce"})
```

Uma linha que começa com `>` vai direto para o celular. Exemplo: `>{"t":"music","n":"volumeup"}`.

Para ver o que o Gadgetbridge recebe:

```bash
adb logcat --pid=$(adb shell pidof nodomain.freeyourgadget.gadgetbridge) | grep "UART RX LINE"
```

---

## 7. Protocolo (resumo)

O Bluetooth usa o Nordic UART Service, o mesmo do Bangle.js:

| UUID | Direção |
|---|---|
| `6e400001-b5a3-f393-e0a9-e50e24dcca9e` | serviço |
| `6e400002-…` (RX, escrita) | celular → relógio |
| `6e400003-…` (TX, notify) | relógio → celular |

- **Celular → relógio:** `setTime(...)`, `E.setTimeZone(...)` e linhas `\x10GB({...})\n` com `t` = `notify`, `notify-`, `call`, `musicinfo`, `musicstate`, `weather`, `find`, `nav`, `alarm`, `audio`, `is_gps_active`, `actfetch`, `listRecs` e `relogio` (o controle remoto).
- **Relógio → celular:** um JSON por linha, terminado em **`\r\n`**. Exemplos: `{"t":"music","n":"next"}`, `{"t":"call","n":"REJECT"}`, `{"t":"findPhone","n":true}`, `{"t":"status","bat":100}`.
- Referência: https://www.espruino.com/Gadgetbridge

Nos alarmes, o campo `rep` marca os dias com bits: seg = 1, ter = 2, qua = 4, qui = 8, sex = 16, sáb = 32, dom = 64.

---

## 8. Problemas já resolvidos (para não cair de novo)

| Sintoma | Causa | Solução |
|---|---|---|
| Celular fica em "conectando/sincronizando" para sempre | A característica TX tinha permissão `ReadOpen` sem a propriedade `Read`, e a biblioteca a recusava **sem avisar** | Usar `Read \| Notify` |
| Relógio trava cerca de 2 s ao desconectar | `startAdvertising()` dentro do callback de desconexão | Não chamar; a biblioteca volta a anunciar sozinha |
| "Malformed JSON: Unterminated object" no celular | O Gadgetbridge corta o último caractere antes do `\n` | Terminar as linhas com `\r\n` |
| Texto com lixo enviado | `setValue(const char*)` cai num template | Usar `setValue(String(texto))` |
| `BLEDevice.h` não encontrado | O pacote 4.0.0 mudou a API | `#include <BLE.h>` e `BLE.begin()` |
| Erro de compilação com `enum` ou `struct` | A IDE cria protótipos antes deles | Declarar logo depois dos `#include` |
| Acentos não aparecem | Fonte errada | Fonte `_tf` com `drawUTF8` |
| "Desconecta" toda hora | Cada gravação reinicia o ESP; e o Android restringe a bateria do app | Bateria "Sem restrições" no Gadgetbridge |
| Tela com imagem antiga depois de gravar | O OLED guarda a imagem | Tirar e pôr o USB |
| Botão não responde | Mau contato na protoboard | Reencaixar e usar pernas em diagonal |

---

## 9. O que falta / ideias

- Confirmar se o Gadgetbridge aceita as respostas de atividade (`actfetch`, `actTrksList`).
- Testar a navegação com o OsmAnd e o clima com o Breezy Weather.
- Debounce de 30 ms nos botões.
- Tirar da protoboard e usar bateria LiPo (seção 1).
- Outras ideias: Pomodoro, jogo simples, buzzer ou motor de vibração, sensor BME280, nível da bateria.
