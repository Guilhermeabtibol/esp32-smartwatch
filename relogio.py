#!/usr/bin/env python3
"""Liga o smartwatch (ESP32) ao notebook: hora certa e controle de musica."""
import asyncio
import shutil
import subprocess
import time

from bleak import BleakClient, BleakScanner

NOME = "Watch"
SERVICO = "7a1e0010-5c3b-4b7e-9f55-2412202600a1"
MUSICA = "7a1e0011-5c3b-4b7e-9f55-2412202600a1"
COMANDO = "7a1e0012-5c3b-4b7e-9f55-2412202600a1"
HORA = "7a1e0013-5c3b-4b7e-9f55-2412202600a1"
ACERTAR_A_CADA = 600  # segundos
ACOES = {"anterior": "previous", "proxima": "next", "tocar": "play-pause"}
SEP = "\x1f"
FORMATO = SEP.join(
    ["{{playerInstance}}", "{{status}}", "{{title}}", "{{artist}}"])

player_atual = None


def playerctl(*args):
    r = subprocess.run(["playerctl", *args], capture_output=True, text=True)
    return r.stdout if r.returncode == 0 else ""


def corta(texto, limite):
    """Limita em bytes sem quebrar um acento no meio."""
    texto = " ".join(texto.split())
    return texto.encode()[:limite].decode(errors="ignore")


def musica_atual():
    """Prefere o player que esta tocando; senao, usa o ultimo ou o primeiro."""
    global player_atual
    achados = []
    for linha in playerctl("-a", "metadata", "--format", FORMATO).splitlines():
        partes = linha.split(SEP)
        if len(partes) == 4 and partes[2]:
            achados.append(partes)
    if not achados:
        player_atual = None
        return ""
    escolhido = (
        next((p for p in achados if p[1] == "Playing"), None)
        or next((p for p in achados if p[0] == player_atual), None)
        or achados[0])
    player_atual, estado, titulo, artista = escolhido
    return f"{estado}\n{corta(titulo, 120)}\n{corta(artista, 80)}"


def ao_apertar(_, dados):
    acao = ACOES.get(bytes(dados).decode(errors="ignore"))
    if acao and player_atual:
        print("Botao:", acao)
        playerctl("-p", player_atual, acao)


def hora_local():
    """Segundos desde 1970, ja com o fuso do notebook somado."""
    agora = time.time()
    return str(int(agora + time.localtime(agora).tm_gmtoff))


def verifica():
    """Confere o notebook antes de comecar. Devolve False se nao da para seguir."""
    print("=== Verificando o notebook ===")
    pode_seguir = True

    try:
        r = subprocess.run(["bluetoothctl", "show"],
                           capture_output=True, text=True, timeout=5)
        ligado = "Powered: yes" in r.stdout
    except (OSError, subprocess.TimeoutExpired):
        ligado = False
    if ligado:
        print("[ok]   Bluetooth ligado")
    else:
        print("[erro] Bluetooth desligado. Rode: bluetoothctl power on")
        pode_seguir = False

    if not shutil.which("playerctl"):
        print("[erro] Falta o playerctl. Rode: sudo dnf install playerctl")
        pode_seguir = False
    else:
        print("[ok]   playerctl instalado")
        atual = musica_atual()
        if atual:
            print("[ok]   Musica:", atual.split("\n")[1])
        else:
            print("[aviso] Nenhuma musica aberta agora")
    return pode_seguir


async def conversa():
    print("Procurando o relogio...")
    relogio = await BleakScanner.find_device_by_filter(
        lambda d, a: d.name == NOME or SERVICO in a.service_uuids, timeout=15)
    if relogio is None:
        print("Nao achei. O ESP32 esta ligado?")
        return
    async with BleakClient(relogio) as cliente:
        print("Conectado!")
        await cliente.start_notify(COMANDO, ao_apertar)
        ultima = None
        acertada = None
        while cliente.is_connected:
            if acertada is None or time.monotonic() - acertada > ACERTAR_A_CADA:
                await cliente.write_gatt_char(
                    HORA, hora_local().encode(), response=True)
                acertada = time.monotonic()
                print("Hora acertada:", time.strftime("%H:%M:%S"))
            atual = musica_atual()
            if atual != ultima:
                await cliente.write_gatt_char(
                    MUSICA, atual.encode() or b"\n", response=True)
                print(atual.replace("\n", " | ") or "Nada tocando")
                ultima = atual
            await asyncio.sleep(0.5)
    print("Desconectou.")


async def main():
    while True:
        try:
            await conversa()
        except Exception as erro:
            print("Erro:", erro or type(erro).__name__)
        await asyncio.sleep(3)


if __name__ == "__main__":
    try:
        if verifica():
            asyncio.run(main())
    except KeyboardInterrupt:
        print("\nAte mais!")