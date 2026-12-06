#!/usr/bin/env python3
"""Convertit un dump de la PSRAM de la carte STM32L496G-DISCO en fichier WAV stereo.

Le dump doit commencer a 0x64000000 (debut de la PSRAM). Par exemple, dans la
console GDB de STM32CubeIDE, programme en pause (SEL du joystick) ou arrete :

    dump binary memory psram.bin 0x64000000 0x64100000

puis :

    python psram_to_wav.py psram.bin enregistrement.wav

L'en-tete ecrit par le firmware (bloc 0) donne la frequence d'echantillonnage,
le nombre de micros, la taille de l'anneau et la position d'ecriture : les
blocs sont remis dans l'ordre chronologique (du plus ancien au plus recent).
Canal gauche = M1 (micro gauche), canal droit = M2 (micro droit).
"""
import struct
import sys
import wave

MAGIC = 0x4D525350  # "PSRM"
HEADER_FMT = "<9I"  # voir RecHeader_t dans Core/Src/main.c


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 1
    src, dst = sys.argv[1], sys.argv[2]
    with open(src, "rb") as f:
        dump = f.read()

    (magic, version, fs, channels, frames_per_block, data_offset,
     ring_blocks, write_block, blocks_written) = struct.unpack_from(HEADER_FMT, dump, 0)
    if magic != MAGIC:
        print(f"En-tete absent (magic = 0x{magic:08X}) : le dump commence-t-il bien a 0x64000000 ?")
        return 1
    if version != 1:
        print(f"Version d'en-tete inconnue : {version}")
        return 1

    block_bytes = frames_per_block * channels * 2
    need = data_offset + ring_blocks * block_bytes
    if len(dump) < need:
        print(f"Dump trop court : {len(dump)} octets, il en faut {need}")
        return 1

    def block(i: int) -> bytes:
        start = data_offset + i * block_bytes
        return dump[start:start + block_bytes]

    if blocks_written < ring_blocks:
        order = range(write_block)                       # anneau pas encore plein
    else:
        order = list(range(write_block, ring_blocks)) + list(range(write_block))
    pcm = b"".join(block(i) for i in order)

    with wave.open(dst, "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(fs)
        w.writeframes(pcm)  # int16 little endian entrelaces : format WAV natif

    duration = len(pcm) / (2 * channels * fs)
    print(f"{dst} : {channels} canaux, {fs} Hz, {duration:.2f} s "
          f"({len(order)} blocs sur {ring_blocks}, {blocks_written} ecrits depuis le reset)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
