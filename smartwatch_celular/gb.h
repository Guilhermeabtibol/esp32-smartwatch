// Leitura das mensagens do Gadgetbridge (protocolo do Bangle.js).
// O celular manda linhas como:
//   \x10setTime(1766600000);E.setTimeZone(-3.0);...
//   \x10GB({"t":"notify","id":12,"src":"WhatsApp","title":"Ana","body":"Oi"})
// O texto vem como JavaScript: pode ter \xHH, \uXXXX e aspas simples.
#pragma once

// Acrescenta um caractere Unicode em UTF-8. A fonte da tela só tem
// Latin-1, entao alguns simbolos comuns viram ASCII e o resto e descartado.
inline void poeUTF8(String &s, unsigned long c) {
  switch (c) {
    case 0x2018: case 0x2019: s += '\''; return;
    case 0x201C: case 0x201D: s += '"'; return;
    case 0x2013: case 0x2014: s += '-'; return;
    case 0x2026: s += "..."; return;
    case 0x2022: s += '*'; return;
  }
  if (c < 0x20) {
    if (c == '\n') s += '\n';
    else if (c == '\t') s += ' ';
  } else if (c < 0x80) {
    s += (char)c;
  } else if (c <= 0xFF) {
    s += (char)(0xC0 | (c >> 6));
    s += (char)(0x80 | (c & 0x3F));
  }
  // acima de 0xFF (emoji etc.): a fonte nao tem, fica de fora
}

inline int valorHex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

inline unsigned long leHex(const String &s, int i, int digitos, bool &ok) {
  unsigned long v = 0;
  ok = i + digitos <= (int)s.length();
  for (int k = 0; ok && k < digitos; k++) {
    int d = valorHex(s[i + k]);
    if (d < 0) ok = false;
    else v = v * 16 + d;
  }
  return v;
}

// Quantos bytes de continuacao UTF-8 validos seguem s[i] (0 se nao for UTF-8)
inline int tamanhoUTF8(const String &s, int i) {
  unsigned char c = s[i];
  int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 ? 1 : 0;
  if (extra == 0) return 0;
  for (int k = 1; k <= extra; k++) {
    if (i + k >= (int)s.length() || ((unsigned char)s[i + k] & 0xC0) != 0x80) return 0;
  }
  return extra;
}

inline int pulaEspacos(const String &s, int i) {
  while (i < (int)s.length() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r')) i++;
  return i;
}

// Le um texto entre aspas a partir de s[i]. Devolve a posicao depois dele.
inline int leTexto(const String &s, int i, String &saida) {
  char aspa = s[i++];
  int n = s.length();
  while (i < n && s[i] != aspa) {
    unsigned char c = s[i];
    if (c == '\\' && i + 1 < n) {
      char e = s[i + 1];
      bool ok = false;
      i += 2;
      if (e == 'n') saida += '\n';
      else if (e == 't' || e == 'r') saida += ' ';
      else if (e == 'x') {
        unsigned long v = leHex(s, i, 2, ok);
        if (ok) { poeUTF8(saida, v); i += 2; }
      } else if (e == 'u') {
        unsigned long v = leHex(s, i, 4, ok);
        if (ok) {
          i += 4;
          // par substituto (emoji): junta e descarta
          if (v >= 0xD800 && v <= 0xDBFF && i + 5 < n && s[i] == '\\' && s[i + 1] == 'u') {
            bool ok2;
            leHex(s, i + 2, 4, ok2);
            if (ok2) i += 6;
            v = 0x1F600;
          }
          poeUTF8(saida, v);
        }
      } else if (e == 'b' || e == 'f' || e == 'v' || e == '0') {
        // ignora
      } else {
        saida += e;  // \" \\ \/ \'
      }
    } else if (c >= 0x80) {
      int extra = tamanhoUTF8(s, i);
      if (extra > 0) {  // ja e UTF-8: copia, menos o que a fonte nao tem
        unsigned long v = c & (0x3F >> extra);
        for (int k = 1; k <= extra; k++) v = (v << 6) | ((unsigned char)s[i + k] & 0x3F);
        poeUTF8(saida, v);
        i += extra + 1;
      } else {  // byte solto: trata como Latin-1
        poeUTF8(saida, c);
        i++;
      }
    } else {
      saida += (char)c;
      i++;
    }
  }
  return i + 1;
}

// Pula um valor qualquer: texto, numero, objeto, lista, true/false/null
inline int pulaValor(const String &s, int i) {
  int n = s.length();
  i = pulaEspacos(s, i);
  if (i >= n) return n;
  if (s[i] == '"' || s[i] == '\'') {
    String lixo;
    return leTexto(s, i, lixo);
  }
  if (s[i] == '{' || s[i] == '[') {
    int nivel = 0;
    while (i < n) {
      char c = s[i];
      if (c == '"' || c == '\'') {
        String lixo;
        i = leTexto(s, i, lixo);
        continue;
      }
      if (c == '{' || c == '[') nivel++;
      if (c == '}' || c == ']') {
        nivel--;
        if (nivel == 0) return i + 1;
      }
      i++;
    }
    return n;
  }
  while (i < n && s[i] != ',' && s[i] != '}' && s[i] != ']') i++;
  return i;
}

// Procura uma chave no primeiro nivel do objeto e copia o valor.
// Textos saem sem aspas e ja decodificados; o resto sai como veio.
inline bool campo(const String &json, const char *chave, String &valor) {
  int n = json.length();
  int i = pulaEspacos(json, 0);
  if (i >= n || json[i] != '{') return false;
  i++;
  while (i < n) {
    i = pulaEspacos(json, i);
    if (i >= n || json[i] == '}') return false;
    String nome;
    if (json[i] == '"' || json[i] == '\'') {
      i = leTexto(json, i, nome);
    } else {  // chave sem aspas, como em JavaScript
      while (i < n && json[i] != ':' && json[i] != ' ') nome += json[i++];
    }
    i = pulaEspacos(json, i);
    if (i >= n || json[i] != ':') return false;
    i = pulaEspacos(json, i + 1);
    if (nome == chave) {
      valor = "";
      if (i < n && (json[i] == '"' || json[i] == '\'')) {
        leTexto(json, i, valor);
      } else {
        int fim = pulaValor(json, i);
        valor = json.substring(i, fim);
        valor.trim();
      }
      return true;
    }
    i = pulaEspacos(json, pulaValor(json, i));
    if (i < n && json[i] == ',') i++;
  }
  return false;
}

// Tira o objeto de dentro de GB({...}). Devolve false se a linha nao tiver.
inline bool extraiGB(const String &linha, String &json) {
  int i = linha.indexOf("GB(");
  if (i < 0) return false;
  i = pulaEspacos(linha, i + 3);
  if (i >= (int)linha.length() || linha[i] != '{') return false;
  int fim = pulaValor(linha, i);
  json = linha.substring(i, fim);
  return true;
}

// Numero logo depois de um trecho, ex.: numeroApos(linha, "setTime(", v)
inline bool numeroApos(const String &linha, const char *trecho, double &valor) {
  int i = linha.indexOf(trecho);
  if (i < 0) return false;
  const char *inicio = linha.c_str() + i + strlen(trecho);
  char *fim;
  valor = strtod(inicio, &fim);
  return fim != inicio;
}

// Copia o item k (0, 1, 2...) de uma lista JSON "[a,b,c]". Devolve false se nao houver.
inline bool itemLista(const String &lista, int k, String &item) {
  int n = lista.length();
  int i = pulaEspacos(lista, 0);
  if (i >= n || lista[i] != '[') return false;
  i++;
  for (int atual = 0; i < n; atual++) {
    i = pulaEspacos(lista, i);
    if (i >= n || lista[i] == ']') return false;
    int fim = pulaValor(lista, i);
    if (atual == k) {
      item = lista.substring(i, fim);
      return true;
    }
    i = pulaEspacos(lista, fim);
    if (i < n && lista[i] == ',') i++;
  }
  return false;
}
