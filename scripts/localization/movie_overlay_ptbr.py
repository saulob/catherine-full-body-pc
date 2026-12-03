"""Builds src/movie_overlay_ptbr_data.inc: the pt-BR picture text for the English burned into a few movies.

Every row is numbers and text: a rectangle in the decoded picture, the frames it covers, how the English pixels look
(luma range, chroma centre and tolerance), the Portuguese and its style. Moving text belongs to a track from
movie_overlay_ptbr_tracks.json: the picture corners of a plane rectangle at key frames, measured offline from the
movies (numbers only). The movies are only read here, from the prepared game, to verify the files (size, CRC32 of the
first MiB) and to measure each row's English pixel count; nothing of the pictures is written.

    py -I scripts/localization/movie_overlay_ptbr.py <prepared game folder>   (needs ffmpeg and numpy)
"""
import hashlib
import json
import os
import subprocess
import sys
import zlib

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, '..', '..', 'src', 'movie_overlay_ptbr_data.inc')
TRACKS = json.load(open(os.path.join(HERE, 'movie_overlay_ptbr_tracks.json'), encoding='utf-8'))

# Styles (movie_overlay_ptbr.cpp).
(CENTER, RIGHT, ITALIC, SHADOW, BOLD, FLAT, PLATE, KEEP, STEADY, SAMPLE, TOP, UPRIGHT, GRADIENT,
 OUTLINE, DIM, CONDENSED) = (1 << i for i in range(16))
STYLE_NAMES = ['Center', 'Right', 'Italic', 'Shadow', 'Bold', 'Flat', 'Plate', 'Keep', 'Steady', 'Sample', 'Top',
               'Upright', 'Gradient', 'Outline', 'Dim', 'Condensed']

NEUTRAL = (127, 128, 8)
PINK = (140, 200, 40)
WHITE = (235, 128, 128)
SHADOW_DARK = (16, 128, 128)


def row(first, last, rect, text, lo=150, hi=255, chroma=(128, 128, 0), grow=2, colour=WHITE, fill=SHADOW_DARK, px=20,
        style=SHADOW, dy=0, track=None, lead=0, ref=None, bright=0):
    return dict(first=first, last=last, rect=rect, text=text, lo=lo, hi=hi, chroma=chroma, grow=grow, colour=colour,
                fill=fill, px=px, style=style, dy=dy, track=track, lead=lead, ref=ref, bright=bright)


def tracked(movie, track, rect, text, **kw):
    """One row per interval the track's plane is shown in."""
    return [row(a, b, rect, text, track=track, **kw) for a, b in TRACKS[movie][track]['intervals']]


def hud(first, last, rect, text, px=19, **kw):
    kw.setdefault('lo', 100)
    kw.setdefault('chroma', NEUTRAL)
    kw.setdefault('style', SHADOW | STEADY | SAMPLE | DIM)
    kw.setdefault('colour', (200, 128, 128))
    return row(first, last, rect, text, px=px, **kw)


def level(first, last):
    return row(first, last, (1182, 48, 98, 44), 'NÍVEL', lo=40, chroma=(137, 182, 40), grow=2, colour=(110, 137, 186),
               px=46, style=ITALIC | BOLD | STEADY | SAMPLE | DIM)


def best_record(movie):
    """The tilted pink "Best Record" script, cut by the right edge: a fixed quad running past the edge."""
    return tracked(movie, 'best', (0, 0, 260, 80), 'Melhor recorde', lo=40, hi=235, chroma=(150, 195, 45), grow=2,
                   colour=(125, 146, 195), px=64, style=BOLD | STEADY | SAMPLE | DIM)


def options(first, last):
    """The dim end of the OPTIONS button label ("…IONS") left of MENU: the end of "OPÇÕES", cut the same way."""
    return row(first, last, (196, 663, 29, 15), 'ÇÕES', lo=36, hi=110, chroma=(128, 128, 16), grow=1,
               colour=(60, 128, 128), px=12, style=RIGHT | UPRIGHT | STEADY | SAMPLE | DIM)


def babel_message(first, last, text):
    return row(first, last, (424, 621, 780, 36), text, lo=170, grow=3, px=24, style=CENTER | SHADOW | SAMPLE | DIM)


BABEL_CLIMB = 'Suba 2 degraus'


def panel(first, last, text, h=192):
    return row(first, last, (421, 250, 187, h), text, lo=100, grow=1, px=13, colour=(150, 128, 128),
               style=SAMPLE | TOP)


# mov429 staff roll: the pink role headings only (names, companies, song titles and legal lines stay). Each scrolls up
# 6.024 px per frame; the rows hold the frame it enters at the bottom, its rectangle then, and the Portuguese ("|" is a
# line break). Tracked offline on the pink chroma of the player's file.
CREDIT_ROWS = [
    (225, 412, 1098, 1088, 260, 44, 'EQUIPE'),
    (289, 476, 1098, 1084, 321, 44, 'Diretor'),
    (321, 508, 1096, 1083, 444, 44, 'Diretor de arte'),
    (353, 540, 1098, 1085, 403, 44, 'Compositor'),
    (392, 579, 1098, 1087, 812, 44, 'Diretor de planejamento de eventos'),
    (424, 611, 1098, 1086, 812, 44, 'Roteiro e planejamento de eventos'),
    (464, 651, 1098, 1085, 688, 44, 'Planejador de eventos de campo'),
    (496, 683, 1098, 1085, 512, 44, 'Planejador de eventos'),
    (536, 723, 1098, 1084, 812, 44, 'Diretor de sistema e quebra-cabeças'),
    (568, 755, 1098, 1083, 812, 44, 'Planejador de sistema e quebra-cabeças'),
    (631, 818, 1098, 1087, 539, 44, 'Designer-chefe'),
    (663, 850, 1098, 1087, 812, 44, 'Diretor de eventos e animação'),
    (695, 882, 1098, 1086, 556, 44, 'Designer de eventos'),
    (735, 922, 1098, 1085, 668, 44, 'Designer de interface'),
    (783, 970, 1098, 1084, 804, 44, 'Designer de fases e campo'),
    (823, 1010, 1098, 1083, 801, 44, 'Modelador de personagens 3D'),
    (934, 1121, 1098, 1086, 617, 44, 'Designer de movimento'),
    (974, 1161, 1098, 1085, 464, 44, 'Designer 2D'),
    (1022, 1209, 1098, 1084, 552, 44, 'Designer de efeitos'),
    (1094, 1280, 1098, 1082, 682, 44, 'Programador-chefe'),
    (1125, 1312, 1098, 1088, 812, 44, 'Programador de eventos e gráficos'),
    (1149, 1336, 1098, 1087, 665, 44, 'Programador de campo'),
    (1173, 1360, 1098, 1087, 812, 44, 'Programador das fases de quebra-cabeça'),
    (1197, 1384, 1098, 1085, 807, 44, 'Programador de interface'),
    (1221, 1408, 1098, 1086, 804, 44, 'Programador de rede'),
    (1245, 1432, 1096, 1085, 807, 44, 'Programador assistente'),
    (1285, 1472, 1098, 1085, 661, 44, 'Planejador de eventos de DLC'),
    (1309, 1496, 1098, 1083, 702, 44, 'Designer de eventos de DLC'),
    (1333, 1520, 1098, 1086, 812, 44, 'Programador de eventos de DLC'),
    (1357, 1543, 1098, 1082, 812, 44, 'Designer de som de eventos de DLC'),
    (1396, 1583, 1098, 1087, 658, 44, 'Produção de som'),
    (1420, 1607, 1184, 1087, 597, 44, 'Produtor de som'),
    (1444, 1631, 1184, 1086, 566, 44, 'Diretor de som'),
    (1468, 1655, 1186, 1085, 576, 44, 'Compositor principal'),
    (1492, 1679, 1184, 1085, 590, 44, 'Designer de som'),
    (1548, 1735, 1098, 1084, 729, 44, 'Música de abertura'),
    (1620, 1806, 1164, 1082, 219, 44, 'Letra'),
    (1667, 1854, 1098, 1087, 627, 44, 'Música de encerramento'),
    (1683, 1870, 1162, 1086, 260, 44, 'Guitarra'),
    (1731, 1918, 1162, 1086, 287, 44, 'Coro'),
    (1811, 1998, 1098, 1086, 812, 44, 'Música extra'),
    (1851, 2037, 1164, 1082, 219, 44, 'Letra'),
    (1875, 2062, 1098, 1085, 393, 44, 'Música extra'),
    (1890, 2077, 1154, 1087, 236, 44, 'Música'),
    (1914, 2101, 1154, 1087, 457, 44, 'Letrista'),
    (1946, 2133, 1152, 1086, 263, 44, 'Cantor'),
    (1971, 2158, 1098, 1082, 532, 44, 'Música extra'),
    (1986, 2173, 1154, 1085, 236, 44, 'Música'),
    (2010, 2197, 1154, 1084, 457, 44, 'Letrista'),
    (2034, 2221, 1152, 1084, 263, 44, 'Cantor'),
    (2074, 2261, 1096, 1083, 637, 44, 'Animação'),
    (2105, 2292, 1182, 1088, 709, 44, 'Diretor de animação,'),
    (2137, 2332, 1182, 1087, 728, 92, 'Design de personagens da animação,|Supervisor de animação'),
    (2169, 2356, 1184, 1087, 457, 44, 'Diretor de CGI'),
    (2193, 2380, 1182, 1086, 444, 44, 'Diretor de arte'),
    (2217, 2404, 1186, 1085, 724, 44, 'Supervisor de intervalação'),
    (2241, 2428, 1184, 1085, 450, 44, 'Estilista de cores'),
    (2265, 2452, 250, 1084, 529, 44, 'Animação-chave'),
    (2368, 2555, 250, 1088, 710, 44, 'Intervalação'),
    (2528, 2715, 182, 1084, 767, 44, 'Estilista de cores assistente'),
    (2552, 2739, 184, 1084, 403, 44, 'Arte-final e pintura'),
    (2807, 2994, 184, 1083, 454, 44, 'Cenários'),
    (2855, 3041, 184, 1082, 413, 44, 'Composição'),
    (2910, 3097, 184, 1087, 750, 44, 'Gerente de produção'),
    (2942, 3129, 182, 1086, 733, 44, 'Produtor de animação'),
    (2966, 3153, 184, 1086, 416, 44, 'Produção'),
    (2998, 3185, 1120, 1085, 712, 44, 'Animação de abertura'),
    (3014, 3201, 1186, 1084, 345, 44, 'Diretores'),
    (3046, 3233, 1186, 1083, 352, 44, 'Produtor'),
    (3070, 3257, 1184, 1083, 535, 44, 'Produção de CG'),
    (3094, 3280, 1184, 1082, 716, 44, 'Produção criativa'),
    (3117, 3304, 1186, 1088, 413, 44, 'Produção'),
    (3141, 3328, 1120, 1087, 790, 44, 'Eventos e animação'),
    (3173, 3360, 1186, 1086, 396, 44, 'Artista principal'),
    (3197, 3384, 1182, 1086, 226, 44, 'Artista'),
    (3261, 3448, 1186, 1084, 352, 44, 'Produtor'),
    (3285, 3472, 1182, 1084, 671, 44, 'Produtor assistente'),
    (3309, 3496, 1186, 1083, 722, 44, 'Apoio à produção'),
    (3349, 3535, 162, 1082, 798, 44, 'Captura de movimentos'),
    (3388, 3575, 272, 1087, 474, 44, 'Equipe de filmagem'),
    (3444, 3631, 272, 1085, 450, 44, 'Equipe de design'),
    (3492, 3679, 266, 1084, 694, 44, 'Equipe de suporte técnico'),
    (3532, 3719, 266, 1087, 556, 44, 'Gerente de equipe'),
    (3564, 3751, 272, 1083, 491, 44, 'Ator de captura de movimentos'),
    (3644, 3831, 162, 1084, 206, 44, 'ELENCO'),
    (3659, 3846, 184, 1087, 573, 44, 'Vozes dos personagens'),
    (4281, 4468, 248, 1084, 569, 44, 'Personagens secundários'),
    (4416, 4603, 250, 1086, 710, 44, 'DLC: Vozes da Catherine'),
    (4719, 4906, 250, 1085, 522, 44, 'Narrador'),
    (4743, 4930, 250, 1085, 600, 44, 'Narradora'),
    (4782, 4969, 160, 1087, 800, 44, 'Gravação de voz (Japão)'),
    (4807, 4994, 248, 1083, 566, 44, 'Diretor de som'),
    (4831, 5017, 248, 1082, 712, 44, 'Editor de efeitos sonoros'),
    (4855, 5041, 248, 1082, 603, 44, 'Técnico de gravação'),
    (4878, 5065, 248, 1087, 416, 44, 'Edição de som'),
    (4902, 5089, 250, 1087, 688, 44, 'Seção de produção'),
    (4926, 5113, 160, 1084, 800, 44, 'Gravação de voz (América do Norte)'),
    (4950, 5137, 250, 1086, 710, 44, 'Produtor executivo da PCB'),
    (4974, 5161, 244, 1085, 576, 44, 'Direção de elenco'),
    (4998, 5185, 250, 1084, 552, 44, 'Edição de diálogos'),
    (5030, 5217, 248, 1084, 294, 44, 'Seleção de elenco'),
    (5054, 5241, 250, 1083, 710, 44, 'Coordenador de produção'),
    (5133, 5320, 1182, 1087, 603, 44, 'Presidente e COO'),
    (5157, 5344, 1182, 1086, 728, 44, 'VP executivo de publicação e estratégia'),
    (5181, 5368, 1180, 1086, 542, 44, 'VP sênior, publicação'),
    (5205, 5392, 1180, 1085, 563, 44, 'Diretor sênior'),
    (5213, 5400, 1178, 1085, 732, 44, 'de planejamento corporativo'),
    (5237, 5424, 1182, 1085, 722, 44, 'Gerente de publicação'),
    (5261, 5448, 1182, 1084, 728, 44, 'Analista de previsão e pesquisa'),
    (5285, 5472, 1182, 1084, 600, 44, 'Analista financeiro'),
    (5309, 5496, 1182, 1083, 728, 44, 'Analista de planejamento de negócios'),
    (5333, 5519, 1178, 1082, 610, 44, 'VP de produção'),
    (5356, 5543, 1182, 1088, 728, 44, 'Diretor de produção'),
    (5380, 5567, 1182, 1087, 728, 44, 'Produtor de localização sênior'),
    (5404, 5591, 1178, 1087, 732, 44, 'Produtor de localização associado'),
    (5428, 5615, 1178, 1087, 410, 44, 'Tradutores'),
    (5460, 5647, 1178, 1083, 732, 44, 'Tradutores (Catherine original)'),
    (5492, 5679, 1182, 1085, 728, 44, 'Engenharia de localização'),
    (5524, 5711, 1182, 1084, 274, 44, 'Editores'),
    (5563, 5750, 1182, 1087, 728, 44, 'Editores (Catherine original)'),
    (5604, 5791, 1180, 1085, 730, 44, 'Gerente sênior, QA e suporte ao desenvolvimento'),
    (5627, 5814, 1178, 1088, 732, 44, 'Gerente assistente de QA'),
    (5651, 5838, 1182, 1087, 728, 44, 'Especialista em submissões'),
    (5675, 5862, 1180, 1087, 314, 44, 'Líder de QA'),
    (5699, 5886, 1180, 1086, 730, 44, 'Especialista em conformidade de QA'),
    (5723, 5910, 1180, 1088, 386, 44, 'Testadores de QA'),
    (5787, 5974, 1182, 1083, 728, 44, 'Diretor de marketing'),
    (5811, 5998, 1180, 1083, 730, 44, 'Gerente de marketing sênior'),
    (5835, 6021, 1182, 1082, 728, 44, 'Gerente de marketing de produto'),
    (5858, 6053, 1178, 1088, 732, 92, 'Gerente associado de|marketing de produto'),
    (5890, 6085, 1178, 1087, 732, 92, 'Gerente associado de|marketing de produto'),
    (5922, 6109, 1182, 1086, 728, 44, 'Especialista em marketing de produto'),
    (5946, 6133, 1180, 1086, 695, 44, 'Gerente de RP sênior'),
    (5970, 6157, 1178, 1085, 732, 44, 'Gerente de RP associado'),
    (5994, 6181, 1182, 1085, 461, 44, 'Especialista em RP'),
    (6018, 6205, 1178, 1084, 569, 44, 'Gerente de tráfego'),
    (6042, 6229, 1182, 1083, 728, 44, 'Gerente de serviços criativos'),
    (6066, 6253, 1180, 1083, 634, 44, 'Designer gráfico'),
    (6090, 6276, 1182, 1082, 644, 44, 'Artistas de produção'),
    (6121, 6308, 1180, 1088, 730, 44, 'Desenvolvedor web sênior'),
    (6145, 6332, 1178, 1087, 573, 44, 'Desenvolvedor web'),
    (6169, 6356, 1178, 1087, 525, 44, 'Web designer'),
    (6193, 6380, 1180, 1086, 730, 44, 'Produtor de mídia sênior'),
    (6217, 6404, 1182, 1085, 580, 44, 'Produtor de mídia'),
    (6241, 6428, 1182, 1085, 580, 44, 'Associado de mídia'),
    (6265, 6460, 1178, 1084, 732, 92, 'Gerente sênior,|Operações de vendas e administração'),
    (6297, 6484, 1180, 1084, 539, 44, 'Gerente de vendas'),
    (6321, 6508, 1182, 1083, 728, 44, 'Gerente de promoções digitais'),
    (6345, 6531, 1180, 1082, 730, 44, 'Administradores de vendas'),
    (6376, 6563, 1182, 1087, 728, 44, 'Especialista em operações digitais'),
    (6416, 6603, 226, 1087, 734, 44, 'Diretor comercial EMEA'),
    (6440, 6627, 246, 1086, 714, 44, 'Gerente de contas sênior EMEA'),
    (6464, 6651, 244, 1085, 716, 44, 'Gerente de operações sênior EMEA'),
    (6488, 6675, 246, 1085, 714, 44, 'Gerente de marketing de produto EMEA'),
    (6512, 6699, 246, 1084, 714, 44, 'Gerente de marketing de produto EMEA'),
    (6536, 6723, 246, 1087, 654, 44, 'Gerente de RP EMEA'),
    (6560, 6747, 242, 1083, 718, 44, 'Gerente júnior de RP e comunidade'),
    (6584, 6770, 246, 1082, 714, 44, 'Assistente de RP e marketing EMEA'),
    (6623, 6810, 162, 1087, 798, 44, 'Desenvolvimento da localização'),
    (6647, 6834, 246, 1087, 714, 44, 'Coordenador de projeto'),
    (6687, 6874, 244, 1086, 637, 44, 'Gerente geral'),
    (6711, 6898, 246, 1085, 714, 44, 'Líder de projeto e programador principal'),
    (6735, 6922, 244, 1085, 716, 44, 'Designer gráfico e editor de vídeo'),
    (6783, 6970, 160, 1084, 800, 44, 'Localização para idiomas adicionais'),
    (6807, 6994, 246, 1083, 714, 44, 'Gerente de localização'),
    (6831, 7018, 246, 1083, 603, 44, 'Gerente de projeto'),
    (6855, 7041, 246, 1082, 352, 44, 'Produtor'),
    (6886, 7073, 236, 1087, 724, 44, 'Gerente global de engenharia de localização'),
    (6910, 7097, 244, 1087, 716, 44, 'Líderes globais de projeto de engenharia de localização'),
    (6966, 7153, 236, 1085, 724, 44, 'Gerente de LQA'),
    (6990, 7177, 246, 1085, 603, 44, 'Gerente de projeto'),
    (7014, 7201, 246, 1084, 447, 44, 'Líder de projeto'),
    (7038, 7225, 244, 1083, 716, 44, 'Gerente de projeto sênior'),
    (7062, 7249, 242, 1083, 532, 44, 'Líder associado'),
    (7086, 7273, 246, 1083, 478, 44, 'Testador sênior'),
    (7109, 7296, 246, 1088, 692, 44, 'Técnico de ferramentas de LQA'),
    (7134, 7321, 242, 1084, 270, 44, 'Testadores'),
    (7198, 7384, 162, 1082, 798, 44, 'EQUIPE DO CATHERINE ORIGINAL'),
    (7205, 7392, 218, 1086, 318, 44, 'Diretor'),
    (7213, 7400, 216, 1085, 744, 44, 'Roteiro original e game design'),
    (7237, 7424, 214, 1085, 444, 44, 'Diretor de arte'),
    (7261, 7448, 216, 1087, 403, 44, 'Compositor'),
    (7285, 7472, 218, 1084, 742, 44, 'Planejador de eventos e campo'),
    (7325, 7512, 218, 1083, 742, 44, 'Planejador das fases de quebra-cabeça'),
    (7373, 7560, 216, 1084, 573, 44, 'Planejador de sistema'),
    (7396, 7583, 214, 1087, 624, 44, 'Planejador assistente'),
    (7420, 7607, 216, 1086, 539, 44, 'Designer-chefe'),
    (7444, 7631, 218, 1086, 552, 44, 'Designer de eventos'),
    (7516, 7703, 218, 1084, 665, 44, 'Designer de interface'),
    (7540, 7727, 216, 1083, 744, 44, 'Designer de fases e campo'),
    (7564, 7751, 216, 1083, 744, 44, 'Modelador de personagens 3D'),
    (7619, 7806, 218, 1088, 614, 44, 'Designer de movimento'),
    (7683, 7870, 218, 1085, 549, 44, 'Designer de efeitos'),
    (7715, 7902, 216, 1085, 682, 44, 'Programador-chefe'),
    (7739, 7926, 218, 1088, 692, 44, 'Programador de eventos'),
    (7763, 7950, 218, 1084, 661, 44, 'Programador de campo'),
    (7787, 7974, 218, 1086, 742, 44, 'Programador das fases de chefe'),
    (7811, 7998, 218, 1083, 742, 44, 'Subprogramador das fases de chefe'),
    (7835, 8021, 218, 1082, 742, 44, 'Programador de interface'),
    (7874, 8061, 216, 1088, 733, 44, 'Programador de som'),
    (7898, 8085, 214, 1087, 746, 44, 'Programador assistente'),
    (7922, 8109, 216, 1086, 744, 44, 'Designer de som-chefe'),
    (7946, 8133, 216, 1086, 590, 44, 'Designer de som'),
    (7994, 8181, 162, 1085, 532, 44, 'Agradecimentos especiais'),
    (8026, 8213, 162, 1084, 798, 44, 'Depto. de Vendas e Negócios Musicais'),
    (8042, 8229, 218, 1087, 742, 44, 'Gerente de departamento'),
    (8066, 8253, 216, 1083, 406, 44, 'Equipe de vendas'),
    (8098, 8284, 216, 1082, 743, 44, 'Equipe de negócios musicais'),
    (8145, 8332, 162, 1087, 798, 44, 'Depto. de Promoções e Licenciamento'),
    (8162, 8349, 218, 1084, 742, 44, 'Gerente de departamento'),
    (8185, 8372, 218, 1086, 603, 44, 'Equipe de promoção'),
    (8257, 8444, 218, 1084, 742, 44, 'Equipe de licenciamento'),
    (8329, 8515, 162, 1082, 798, 44, 'Depto. de Relações de Produto'),
    (8345, 8531, 218, 1082, 742, 44, 'Equipe de suporte ao produto'),
    (8408, 8595, 216, 1087, 744, 44, 'Equipe de promoção de negócios no exterior'),
    (8425, 8612, 250, 1083, 348, 44, 'Gerente'),
    (8472, 8659, 160, 1085, 800, 44, 'Departamento de administração'),
    (8480, 8667, 216, 1084, 644, 44, 'Diretor corporativo'),
    (8552, 8739, 162, 1084, 607, 44, 'Gerente de projeto'),
    (8576, 8763, 162, 1083, 798, 44, 'Assistente de gerente de projeto'),
    (8599, 8786, 162, 1088, 798, 44, 'Divisão de software de consumo'),
    (8608, 8794, 216, 1082, 744, 44, 'Gerente geral, VP sênior'),
    (8631, 8818, 218, 1087, 685, 44, 'Produtor executivo'),
    (8655, 8842, 218, 1087, 352, 44, 'Produtor'),
    (8679, 8866, 162, 1087, 512, 44, 'Desenvolvimento'),
]


def credit(first, last, x, y, w, h, text):
    return row(first, last, (x, y, w, h), text.replace('|', '\n'), lo=30, hi=200, chroma=(145, 231, 70), grow=2,
               colour=(95, 145, 231), fill=(110, 128, 128), px=40, style=PLATE | TOP | UPRIGHT, dy=-6024)


def phone():
    """mov319: the phone menu, the mail list and the open mail (texts from cellphone.json and the phone art)."""
    m = 'movie2/mov319.usm'
    # The pink highlight (luma up to 111, chroma 70..112 away while it pulses) is never keyed: white text is anything
    # from luma 140, dim grey text (on grey rows) neutral from 78.
    light = dict(lo=140, grow=2, colour=(215, 128, 128))
    rows = []
    for y, label, sub, right in [(170, 'ENTRADA', 'Recebidas', 401), (190, 'SAÍDA', 'Enviadas', 401),
                                 (210, 'FILMES', 'Vídeos', 393), (230, 'PRÊMIOS', 'Pontuação', 401),
                                 (250, 'DIÁRIO', 'Salvar/Carregar', 0)]:
        rows += tracked(m, 'menu', (244, y - 4, 94, 18), label, px=16, style=UPRIGHT | BOLD | SAMPLE, **light)
        if right:
            rows += tracked(m, 'menu', (340, y - 4, right - 340, 18), sub, px=12, style=RIGHT | UPRIGHT | SAMPLE,
                            **light)
        else:
            rows += tracked(m, 'menu', (354, y - 4, 120, 18), sub, px=12, style=UPRIGHT | SAMPLE, **light)
    dim = dict(lo=78, chroma=(128, 128, 30), bright=140, grow=2, colour=(200, 128, 128))
    subjects = ['Espera um pouco...', 'Só pra saber de você', 'Parabéns!', 'Aos nossos clientes 2/2',
                'Aos nossos clientes 1/2']
    for k, (base, subject) in enumerate(zip([28, 87, 146, 204, 263], subjects)):
        group = 'row%d' % (k + 1)
        rows += tracked(m, group, (188, base + 11, 32, 18), 'Abril', px=15, style=UPRIGHT | SAMPLE, **dim)
        if k == 2:
            rows += tracked(m, group, (313, base + 11, 185, 15), 'Vênus da Meia-Noite', px=13,
                            style=UPRIGHT | SAMPLE, **dim)
        rows += tracked(m, group, (188, base + 32, 300, 20), subject, px=16, style=SAMPLE, **dim)
    # Dark labels on flat white bars: the bar is refilled, then the label drawn.
    dark = dict(lo=0, hi=110, chroma=(128, 128, 20), grow=1, colour=(40, 128, 128), fill=(235, 128, 128))
    rows += tracked(m, 'head', (193, 45, 36, 18), 'Abril', px=15, style=UPRIGHT | SAMPLE, **dim)
    rows += tracked(m, 'head', (272, 39, 62, 10), 'De', px=12, style=UPRIGHT | BOLD | FLAT, **dark)
    rows += tracked(m, 'head', (284, 52, 200, 17), 'Vênus da Meia-Noite', px=14, style=UPRIGHT | SAMPLE, lo=55,
                    chroma=(106, 138, 40), grow=1, colour=(135, 104, 140))
    rows += tracked(m, 'head', (191, 68, 72, 10), 'Assunto', px=11, style=UPRIGHT | BOLD | FLAT, **dark)
    rows += tracked(m, 'head', (252, 82, 140, 21), 'Parabéns!', px=18, style=CENTER | SAMPLE, **light)
    body = dict(lo=120, chroma=(128, 128, 20), grow=1, colour=(200, 128, 128))
    rows += tracked(m, 'body', (152, 146, 200, 19), 'Ótimas notícias!', px=16, style=SAMPLE, **body)
    rows += tracked(m, 'body', (152, 209, 350, 44),
                    'Parabéns! Você concluiu com sucesso a Fase 1, o Cemitério Subterrâneo!', px=16, lead=21,
                    style=TOP | SAMPLE, **body)
    rows += tracked(m, 'body', (152, 273, 350, 63),
                    'Vá em PRÊMIOS no menu do celular para conferir ou desafiar sua melhor pontuação na Fase 1!',
                    px=16, lead=21, style=TOP | SAMPLE, **body)
    return rows


# Opening credits (mov000, mov037): only the descriptive words; names, companies and the logo stay. Each heading has
# its own track, measured offline (homography per frame); its box is the English heading's, widened where the
# credits' condensed face needs it. "Boss" is the bar owner, "Chefe" in the pt-BR game.
OPENING = [
    # track, text, alignment, English key (lo, hi, chroma), grow
    ('m000_presents', 'apresenta', CONDENSED, (130, 255, (128, 128, 40)), 3),
    ('m000_starring', 'Estrelando', CONDENSED, (130, 255, (128, 128, 40)), 3),
    ('m000_boss', '"Chefe"', CENTER, (130, 255, (128, 128, 40)), 8),  # motion-blurred edges
    ('m000_sheep', 'E as Ovelhas', CENTER, (140, 255, (128, 128, 30)), 3),
    ('m000_animworks', 'Animação', 0, (150, 255, (128, 128, 70)), 3),
    ('m000_chiefdes', 'Designer-chefe', 0, (130, 255, (128, 128, 40)), 3),
    ('m000_chiefprog', 'Programador-chefe', 0, (130, 255, (128, 128, 40)), 3),
    ('m000_artdir', 'Direção de arte', 0, (130, 255, (128, 128, 40)), 3),
    ('m000_music', 'Música', 0, (130, 255, (128, 128, 40)), 3),
    ('m000_directed', 'Direção', 0, (130, 255, (128, 128, 40)), 3),
    ('m037_presents', 'APRESENTA', RIGHT, (170, 255, (134, 120, 48)), 4),  # blue-white neon, not the pink title
    ('m037_starring', 'Estrelando', CENTER, (150, 255, (128, 128, 0)), 4),
    ('m037_boss', '"CHEFE"', CENTER, (120, 255, (128, 128, 30)), 3),
    ('m037_sheep', 'E AS OVELHAS', CENTER, (165, 255, (128, 128, 60)), 8),  # wide pink glow
    ('m037_chiefprog', 'PROGRAMADOR-CHEFE', CENTER, (150, 255, (128, 128, 0)), 2),
    ('m037_artdir', 'Direção de arte', CENTER, (170, 255, (128, 128, 0)), 3),
    ('m037_directed', 'Direção', CENTER, (200, 255, (128, 128, 30)), 3),
    ('m037_produced', 'Produção', CENTER, (150, 255, (128, 128, 0)), 3),
]


# mov413: the reception place card on the table (small dark italic handwriting on cream), tracked while the camera
# pans; the card keeps its own italic face.
CARD = [
    ('m413_name', 'Sra. Katherine McBride', CENTER, (0, 215, (128, 128, 30)), 2),
    ('m413_invite', 'Convite para a recepção', CENTER, (0, 215, (128, 128, 30)), 2),
]


def opening(movie):
    rows = []
    for track, text, align, (lo, hi, chroma), grow in OPENING + CARD:
        if track not in TRACKS.get(movie, {}):
            continue
        _, _, w, h = TRACKS[movie][track]['rect']
        if track.startswith('m413'):
            rows += tracked(movie, track, (0, 0, w, h), text, lo=lo, hi=hi, chroma=chroma, grow=grow,
                            colour=(100, 128, 128), px=min(255, h), style=align | SAMPLE)
            continue
        rows += tracked(movie, track, (0, 0, w, h), text, lo=lo, hi=hi, chroma=chroma, grow=grow,
                        colour=(230, 128, 128), px=min(255, h), style=align | UPRIGHT | BOLD | SAMPLE | DIM)
    return rows


MOVIES = {
    'movie/mov243.usm': (1280, 720, [
        hud(1, 597, (294, 627, 150, 26), BABEL_CLIMB),
        level(1, 597),
        babel_message(44, 96, 'O que é aquilo? Blocos Pesados na área?'),
        babel_message(97, 175, '40 passos vencidos.'),
        babel_message(401, 476, 'Ainda falta muito caminho.'),
        options(2, 597),
    ] + best_record('movie/mov243.usm')),
    'movie/mov244.usm': (1280, 720, [
        hud(1, 597, (294, 627, 150, 26), BABEL_CLIMB),
        level(4, 597),
        babel_message(44, 101, 'O que será que ele vai fazer?'),
        options(3, 597),
    ]),
    'movie/mov245.usm': (1280, 720, [
        hud(1, 597, (294, 627, 150, 26), BABEL_CLIMB),
        level(1, 597),
        babel_message(38, 109, 'Isso é gelo. Mova-se com cuidado.'),
        options(2, 597),
    ]),
    'movie/mov246.usm': (1280, 720, [
        level(1, 597),
        options(3, 597),
    ] + best_record('movie/mov246.usm')),
    'movie2/mov316.usm': (608, 464, [
        panel(100, 162,
              'A primeira fase de Babel é o Altar! Estas escadas atraem os mistérios do universo e são o primeiro '
              'passo no caminho até a área final.\nEstas paredes aleatórias dificultam ainda mais as coisas. Vá em '
              'frente e use sua experiência e intuição para abrir caminho!'),
        panel(163, 243,
              'A segunda fase, o Menir, recebe seu nome das misteriosas pedras erguidas! Só quem se mantiver de pé '
              'diante destes megálitos será vitorioso!\nAs paredes gigantes que surgem quase aleatoriamente separam '
              'os verdadeiros escaladores dos amadores. Vá em frente e use sua experiência e intuição para abrir '
              'caminho!'),
        panel(244, 318,
              'A fase final de Babel, Axis Mundi, o verdadeiro núcleo do universo! Esta é a derradeira prova, '
              'repleta da luz sagrada da origem da existência!', h=86),
        row(244, 318, (421, 338, 187, 56),
            'Você precisa completar a história principal no Teatro Dourado antes de poder desafiar esta fase.',
            lo=25, hi=150, chroma=(118, 157, 30), grow=1, colour=(66, 112, 172), px=13, style=TOP),
        hud(315, 666, (0, 403, 98, 19), BABEL_CLIMB, px=13),
        row(585, 655, (120, 402, 410, 24), 'Como será que eles vão subir desta vez?', lo=170, grow=2, px=16,
            style=CENTER | SHADOW | SAMPLE | DIM),
    ]),
    'movie2/mov304.usm': (608, 464, [
        row(92, 412, (100, 54, 445, 26), 'O que você espera da sua cara-metade?', lo=30, chroma=(136, 165, 35), grow=1,
            colour=(90, 140, 185), px=17, style=0, ref=3481),
        row(413, 532, (448, 317, 124, 19), 'Não diga isso...', lo=200, grow=1, px=16, style=0),
        row(413, 420, (412, 349, 194, 20), 'Só se eu não for pego.', lo=170, chroma=(128, 128, 10), grow=2, px=16,
            style=0),
        # The same reply while selected (421-471): larger, on the pink bar (whose light swirls stay below 205 and far
        # from grey), running past the picture's right edge.
        row(421, 471, (388, 345, 220, 32), 'Só se eu não for pego.', lo=160, chroma=(128, 128, 45), grow=2, px=20,
            style=0, bright=205),
        # Fading out (512-519) over the tinted wall it takes some of its colour.
        row(472, 519, (412, 349, 194, 20), 'Só se eu não for pego.', lo=170, chroma=(128, 128, 24), grow=2, px=16,
            style=SAMPLE | DIM),
        row(570, 687, (448, 317, 124, 19), 'Calma.', lo=200, grow=1, px=16, style=0),
        # The other reply, "Shut up!", white with a dark shadow over white snow and red cloth (unselected):
        # its shadow is erased first, then everything white in its tight box is refilled from the box's
        # edges before the Portuguese is drawn with its own shadow.
        row(570, 640, (478, 347, 84, 23), '', lo=0, hi=60, grow=1, style=KEEP),
        row(570, 640, (478, 347, 84, 23), 'Cala a boca!', lo=170, chroma=(128, 128, 30), grow=2, px=16,
            style=SHADOW | SAMPLE),
        # Selected (641-653): larger, on the pink bar, no shadow.
        row(641, 653, (470, 343, 100, 30), 'Cala a boca!', lo=160, chroma=(128, 128, 45), grow=2, px=20, style=0,
            bright=205),
        row(654, 678, (478, 347, 84, 23), '', lo=0, hi=60, grow=1, style=KEEP),
        row(654, 678, (478, 347, 84, 23), 'Cala a boca!', lo=170, chroma=(128, 128, 30), grow=2, px=16,
            style=SHADOW | SAMPLE | DIM),
    ]),
    # The gold serif title card: upright, heavy, a light-to-deep gold gradient with a dark edge.
    'movie2/mov324.usm': (608, 464, [
        row(683, 758, (12, 198, 590, 66), 'Um novo eu!', lo=60, chroma=(103, 142, 40), grow=2, colour=(165, 98, 142),
            fill=(112, 104, 152), px=66, style=CENTER | BOLD | SAMPLE | UPRIGHT | GRADIENT | OUTLINE),
    ]),
    'movie2/mov413.usm': (1920, 1088, [
        row(556, 662, (40, 452, 1840, 186), 'Um novo eu!', lo=32, chroma=(92, 148, 52), grow=4, colour=(212, 96, 146),
            fill=(150, 86, 160), px=230, style=CENTER | BOLD | SAMPLE | UPRIGHT | GRADIENT | OUTLINE),
    ] + opening('movie2/mov413.usm')),
    'movie2/mov429.usm': (1920, 1088, [credit(*r) for r in CREDIT_ROWS]),
    'movie2/mov319.usm': (608, 464, phone()),
    'movie/mov000.usm': (1920, 1088, opening('movie/mov000.usm')),
    'movie/mov037.usm': (1920, 1088, opening('movie/mov037.usm')),
}


def frames(path, w, h):
    proc = subprocess.Popen(['ffmpeg', '-v', 'error', '-i', path, '-f', 'rawvideo', '-pix_fmt', 'nv12', '-'],
                            stdout=subprocess.PIPE, bufsize=1 << 24)
    size = w * h * 3 // 2
    while True:
        data = proc.stdout.read(size)
        if len(data) < size:
            break
        a = np.frombuffer(data, np.uint8)
        yield a[:w * h].reshape(h, w), a[w * h:].reshape(h // 2, w // 2, 2)
    proc.wait()


def key_mask(r, yy, uv):
    m = (yy >= r['lo']) & (yy <= r['hi'])
    cu, cv, tol = r['chroma']
    if tol:
        near = (abs(uv[..., 0] - cu) + abs(uv[..., 1] - cv)) <= tol
        if r['bright']:
            near |= yy >= r['bright']
        m &= near
    return m


def window(luma, chroma, x0, y0, x1, y1):
    yy = luma[y0:y1, x0:x1]
    uv = chroma[y0 // 2:(y1 + 1) // 2 + 1, x0 // 2:(x1 + 1) // 2 + 1]
    uv = uv.repeat(2, 0).repeat(2, 1)[y0 % 2:y0 % 2 + yy.shape[0], x0 % 2:x0 % 2 + yy.shape[1]].astype(int)
    return yy, uv


def square_to_quad(q):
    x0, y0, x1, y1, x2, y2, x3, y3 = q
    sx, sy = x0 - x1 + x2 - x3, y0 - y1 + y2 - y3
    g = hh = 0.0
    if abs(sx) > 1e-9 or abs(sy) > 1e-9:
        dx1, dx2, dy1, dy2 = x1 - x2, x3 - x2, y1 - y2, y3 - y2
        den = dx1 * dy2 - dx2 * dy1
        if abs(den) > 1e-12:
            g = (sx * dy2 - dx2 * sy) / den
            hh = (dx1 * sy - sx * dy1) / den
    return np.array([[x1 - x0 + g * x1, x3 - x0 + hh * x3, x0], [y1 - y0 + g * y1, y3 - y0 + hh * y3, y0], [g, hh, 1.0]])


def locate(r, tracks, n):
    """The item's picture rectangle at frame n (the movie_overlay_ptbr.cpp Locate), with the picture -> box map and the
    quad's area and visible share for tracked items."""
    if not r['first'] <= n <= r['last']:
        return None
    x, y, w, h = r['rect']
    if r['track'] is None:
        moved = (n - r['first']) * r['dy']
        y += (moved + 500) // 1000 if moved >= 0 else -((-moved + 500) // 1000)
        return dict(rect=(x, y, w, h), to_canvas=None)
    t = tracks[r['track']]
    keys = t['keys']
    if n < keys[0][0] or n > keys[-1][0]:
        return None
    k = 0
    while k + 1 < len(keys) and keys[k + 1][0] <= n:
        k += 1
    if k + 1 < len(keys) and keys[k][0] != n:
        s = (n - keys[k][0]) / (keys[k + 1][0] - keys[k][0])
        q = [(keys[k][1 + i] + (keys[k + 1][1 + i] - keys[k][1 + i]) * s) / 8 for i in range(8)]
    else:
        q = [v / 8 for v in keys[k][1:]]
    tx, ty, tw, th = t['rect']
    m = square_to_quad(q) @ np.array([[1 / tw, 0, (x - tx) / tw], [0, 1 / th, (y - ty) / th], [0, 0, 1.0]])
    corners = m @ np.array([[0, w, w, 0], [0, 0, h, h], [1, 1, 1, 1.0]])
    px, py = corners[0] / corners[2], corners[1] / corners[2]
    area = abs(sum(px[i] * py[(i + 1) % 4] - px[(i + 1) % 4] * py[i] for i in range(4))) / 2
    rx, ry = int(np.floor(px.min())) - 1, int(np.floor(py.min())) - 1
    rw, rh = int(np.ceil(px.max())) + 1 - rx, int(np.ceil(py.max())) + 1 - ry
    full = rw * rh
    c = t['clip']
    if c[2] > c[0]:
        cx0, cy0, cx1, cy1 = max(rx, c[0]), max(ry, c[1]), min(rx + rw, c[2]), min(ry + rh, c[3])
        if cx1 <= cx0 or cy1 <= cy0:
            return None
        rx, ry, rw, rh = cx0, cy0, cx1 - cx0, cy1 - cy0
    return dict(rect=(rx, ry, rw, rh), to_canvas=np.linalg.inv(m), area=area, visible=rw * rh / full)


def keyed(r, at, luma, chroma):
    """English pixels of the row at its placement `at`, scaled to the plane for tracked rows; None when cut."""
    x, y, w, h = at['rect']
    H, W = luma.shape
    if at['to_canvas'] is None:
        if y < 0 or y + h > H:
            return None
        x0, y0, x1, y1 = max(0, x), max(0, y), min(W, x + w), min(H, y + h)
        return int(key_mask(r, *window(luma, chroma, x0, y0, x1, y1)).sum())
    x0, y0, x1, y1 = max(0, x), max(0, y), min(W, x + w), min(H, y + h)
    if x1 - x0 < 2 or y1 - y0 < 2:
        return None
    m = key_mask(r, *window(luma, chroma, x0, y0, x1, y1))
    gy, gx = np.mgrid[y0:y1, x0:x1] + 0.5
    inv = at['to_canvas']
    wz = inv[2, 0] * gx + inv[2, 1] * gy + inv[2, 2]
    u = (inv[0, 0] * gx + inv[0, 1] * gy + inv[0, 2]) / wz
    v = (inv[1, 0] * gx + inv[1, 1] * gy + inv[1, 2]) / wz
    _, _, cw, ch = r['rect']
    m &= (u >= -1) & (v >= -1) & (u <= cw + 1) & (v <= ch + 1)
    seen = at['area'] * at['visible']
    return int(m.sum() * cw * ch / seen) if seen > 1 else None


def compress(keys):
    """Drops keys that linear interpolation between the kept neighbours reproduces to 1/8 px."""
    if len(keys) < 3:
        return keys
    kept = [keys[0]]
    for i in range(1, len(keys) - 1):
        a, b = kept[-1], keys[i + 1]
        ok = True
        j = keys.index(a) + 1
        while ok and j <= i:
            k = keys[j]
            s = (k[0] - a[0]) / (b[0] - a[0])
            ok = all(abs(a[1 + c] + (b[1 + c] - a[1 + c]) * s - k[1 + c]) <= 1 for c in range(8))
            j += 1
        if not ok:
            kept.append(keys[i])
    kept.append(keys[-1])
    return kept


def main():
    game = sys.argv[1]
    lines = ['// Generated by scripts/localization/movie_overlay_ptbr.py: rectangles, frames, colours and text only.', '']
    table = []
    for name, (w, h, rows) in MOVIES.items():
        path = os.path.join(game, 'data', name)
        with open(path, 'rb') as f:
            head = f.read(1 << 20)
        size = os.path.getsize(path)
        ident = 'k' + name.replace('/', '_').replace('.usm', '').title().replace('_', '')
        tracks = {}
        track_names = []
        for t in TRACKS.get(name, {}):
            if any(r['track'] == t for r in rows):
                tracks[t] = dict(TRACKS[name][t], keys=compress(TRACKS[name][t]['keys']))
                track_names.append(t)
        # CFB_OVERLAY_CACHE=<folder> keeps each movie's counts while its rows and tracks stay the same.
        cache = os.environ.get('CFB_OVERLAY_CACHE')
        sig = hashlib.sha1(json.dumps([size, rows, tracks], sort_keys=True, default=str).encode()).hexdigest()
        cached = os.path.join(cache, sig + '.json') if cache else None
        if cached and os.path.exists(cached):
            counts = json.load(open(cached))
        else:
            counts = [[] for _ in rows]
            for n, (luma, chroma) in enumerate(frames(path, w, h)):
                for i, r in enumerate(rows):
                    at = locate(r, tracks, n)
                    if at:
                        c = keyed(r, at, luma, chroma)
                        if c is not None:
                            counts[i].append([n, c])
            if cached:
                os.makedirs(cache, exist_ok=True)
                json.dump(counts, open(cached, 'w'))
        if tracks:
            lines.append('constexpr Key %sKeys[] = {' % ident)
            for t in track_names:
                for k in tracks[t]['keys']:
                    lines.append('    {%d, {%s}},' % (k[0], ', '.join(str(int(v)) for v in k[1:])))
            lines.append('};')
            lines.append('constexpr Track %sTracks[] = {' % ident)
            first = 0
            for t in track_names:
                tx, ty, tw, th = tracks[t]['rect']
                lines.append('    {%d, %d, %d, %d, {%s}, %d, %d}, // %s' % (
                    tx, ty, tw, th, ', '.join(str(v) for v in tracks[t]['clip']), first, len(tracks[t]['keys']), t))
                first += len(tracks[t]['keys'])
            lines.append('};')
        lines.append('constexpr Item %s[] = {' % ident)
        for r, c in zip(rows, counts):
            # A track measured again over more frames keeps the reference of the frames it was measured on first
            # (the heading fully lit), not of the dim or covered frames it now also spans.
            span = tracks[r['track']].get('ref_frames') if r['track'] is not None else None
            c = [v[1] if isinstance(v, list) else v for v in c
                 if not span or not isinstance(v, list) or span[0] <= v[0] <= span[1]]
            c = [v for v in c if v > 0]
            ref = r.get('ref') or (int(np.percentile(c, 75)) if c else 0)
            ref = min(ref, 65535)
            styles = ' | '.join(n for i, n in enumerate(STYLE_NAMES) if r['style'] >> i & 1) or '0'
            text = r['text'].encode('utf-8')
            literal = '"' + ''.join(chr(b) if 32 <= b < 127 and b not in (34, 92) else '\\%03o' % b for b in text) + '"'
            x, y, rw, rh = r['rect']
            track = -1 if r['track'] is None else track_names.index(r['track'])
            lines.append('    {%d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %s, %d, %d, %d, %d, %s},' % (
                r['first'], r['last'], x, y, rw, rh, r['dy'], r['lo'], r['hi'], *r['chroma'], r['grow'], *r['colour'],
                *r['fill'], r['px'], styles, ref, track, r['lead'], r['bright'], literal))
        lines.append('};')
        extra = '%sTracks, %sKeys' % (ident, ident) if tracks else 'nullptr, nullptr'
        table.append('    {{"%s", %d, 0x%08Xu, %d, %d, std::size(%s)}, %s, %s},' % (
            name, size, zlib.crc32(head), w, h, ident, ident, extra))
        print(name, len(rows), 'rows', sum(len(t['keys']) for t in tracks.values()), 'keys', flush=True)
    lines.append('')
    lines.append('constexpr MovieRow kMovies[] = {')
    lines += table
    lines.append('};')
    with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')


if __name__ == '__main__':
    main()
