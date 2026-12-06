# STM32L496-DK — Hello World + 2 micros MEMS + PSRAM (v2)

Projet STM32CubeIDE pour la carte **32L496GDISCOVERY** (STM32L496AGI6). Il :

- affiche **« Hello World! »** sur l'écran LCD 240×240 ;
- acquiert en continu les **2 micros MEMS numériques** de la carte (MP34DT01, gauche et droite) avec le **DFSDM** ;
- affiche en temps réel **2 vu-mètres**, un par micro, avec leur valeur crête ;
- **v2** : teste la **PSRAM externe de 1 Mo** au démarrage, puis y **enregistre en continu les 16 dernières secondes** des 2 micros ;
- **v2** : affiche le **chronogramme** de ces 16 s, relu depuis la PSRAM ;
- **v2** : le bouton **SEL du joystick** fige ou relance l'enregistrement. On peut alors l'exporter au debugger et le convertir en **WAV** avec `scripts/psram_to_wav.py`.

Cette version reprend `STM32L496-DK-micro_v1` (Hello World + vu-mètres), elle-même dérivée de `STM32F7308-DK-micro_v1`. Les détails sont dans [dev-note.md](dev-note.md), §6 pour la PSRAM.

**État** : écran, vu-mètres, test PSRAM, chronogramme et pause SEL validés sur carte. L'export WAV n'est pas encore testé sur carte (voir dev-note).

## Matériel et logiciels

| | |
|---|---|
| Carte | STMicroelectronics 32L496GDISCOVERY (STM32L496G-DISCO) |
| MCU | STM32L496AGI6 — Cortex-M4F à 80 MHz, **1 Mo de flash**, 320 Ko de RAM |
| Écran | 1,54" 240×240, contrôleur ST7789H2, relié par le FMC |
| Micros | 2 × MP34DT01 (PDM) sur une ligne de données commune (PC7), horloge PC2 |
| PSRAM | IS66WV51216EBLL, 512 K × 16 bits = **1 Mo**, FMC NE2 à 0x64000000 |
| Expandeur d'E/S | MFXSTM32L152 (I2C2) : reset écran, LED LD1… |
| IDE | STM32CubeIDE 2.1.1 (GCC 14.3) |
| Drivers BSP/HAL | STM32Cube_FW_L4 V1.18.2 |

## Différences avec le projet STM32F7308-DK

| | F7308-DK | L496G-DISCO |
|---|---|---|
| Micros | 4 (2 paires DMIC) | **2** (1 paire) |
| Chaîne audio | Codec WM8994 → SAI2 en TDM | **DFSDM** du MCU (pas de codec) |
| DMA | DMA2 Stream6, 1 flux TDM | DMA1 Channel4 (gauche) + Channel5 (droite) |
| Flash | 64 Ko internes + QSPI pour les polices | **1 Mo internes** : pas de QSPI, pas de loader externe |
| MPU | À rouvrir pour le FMC et la QSPI | Non utilisé |
| Projet | Généré par CubeMX (`.ioc`) | **Sans `.ioc`** : HAL + BSP seulement (voir dev-note §7) |

## Fonctionnement

```
 Micro gauche (MIC1) ─┐  PDM sur PC7     DFSDM canal 3 (front montant)  → filtre 0 → DMA1 Ch4 ─┐
                      ├───────────────►                                                         ├─► BSP : int32 → int16
 Micro droit  (MIC2) ─┘  horloge PC2     DFSDM canal 2 (front descendant)→ filtre 1 → DMA1 Ch5 ─┘   entrelacés dans mic_buffer[]
                                                                                                         │
                                                                       IT demi-buffer / buffer plein     ▼
                                                                                         App_Mic_ProcessHalf()
                                                                                         (valeur crête par micro)
                                                                                                         │
                                                                                      boucle principale  ▼
 Écran ST7789H2 ◄── FMC ◄── App_LCD_DrawLevels()
```

- Fréquence d'échantillonnage : **16 kHz** par micro, blocs de 256 échantillons (16 ms).
- Format du buffer : l'échantillon `n` du micro `ch` est à `mic_buffer[n*2 + ch]` (ch 0 = gauche, ch 1 = droite).
- Pour ajouter ton propre traitement (filtrage, formation de voie, détection…), c'est dans **`App_Mic_ProcessHalf()`** de `Core/Src/main.c`.

### PSRAM (v2)

```
 App_Mic_ProcessHalf() ──(IT, 1 Ko / 16 ms)──► App_Rec_Store() ──► anneau en PSRAM (1020 blocs = 16,3 s)
                                                                          │
                                                 boucle principale        ▼   relecture de 5 blocs = 1 colonne (80 ms)
                                                 App_Plot_Update() ◄──────┘
                                                        │
                                                        ▼
                                              chronogramme 204 colonnes (curseur blanc = position d'écriture)
```

| Adresse | Contenu |
|---|---|
| 0x64000000 | En-tête (1 Ko) : magic `"PSRM"`, fréquence, canaux, taille de l'anneau, position d'écriture |
| 0x64000400 | Anneau : blocs de 256 trames stéréo int16 entrelacées |

Exporter l'enregistrement :
1. En Debug, appuyer sur **SEL** (l'écran affiche « PAUSE », LD2 s'éteint).
2. Dans la *Debugger Console* : `dump binary memory psram.bin 0x64000000 0x64100000`
3. `python scripts/psram_to_wav.py psram.bin enregistrement.wav` : WAV stéréo 16 kHz, du plus ancien au plus récent.

## Compiler

1. Dans STM32CubeIDE : *File → Open Projects from File System…*, puis choisir le dossier `STM32L496-DK-micro_v1`.
2. Lancer *Build* (configuration **Debug**, en -O0).

Taille mesurée : environ 60 Ko de flash en Debug (-O0), 40 Ko en Release (-Os), 16 Ko de RAM statique. L'anneau d'enregistrement est en PSRAM.

## Flasher la carte

Brancher la carte par le connecteur USB du **ST-LINK**, puis *Run* ou *Debug* dans CubeIDE. Tout est en flash interne : pas de loader externe à installer.

## Organisation du dépôt

```
Core/                                Code applicatif (main.c, interruptions, config HAL, startup)
Drivers/BSP/STM32L496G-Discovery/    Drivers ST de la carte : discovery, lcd, io (MFX), audio
Drivers/BSP/Components/              Composants : st7789h2, mfxstm32l152, cs42l51, Common
Drivers/STM32L4xx_HAL_Driver/        HAL ST (uniquement les modules utilisés)
Drivers/CMSIS/                       CMSIS
Utilities/Fonts/                     Polices du BSP (incluses par le driver LCD, à ne pas compiler à part)
STM32L496AGIX_FLASH.ld               Script de linker (tas de 8 Ko pour le malloc du BSP audio)
scripts/psram_to_wav.py              Conversion d'un dump de la PSRAM en WAV
dev-note.md                          Notes de développement détaillées
```

Le code ajouté est rangé dans les blocs `/* USER CODE BEGIN … */`, comme dans le projet F7.

## Diagnostic

| Symptôme | Cause probable |
|---|---|
| LD2 (verte) clignote vite (100 ms) | Écran non détecté |
| Message rouge « PSRAM … » | Test PSRAM en échec : le message indique l'étape (bus de données, ligne d'adresse, case précise), voir dev-note §6 |
| LD2 clignote, programme figé, IT coupées | `BSP_ErrorHandler` : MFX/I2C2 ne répond pas, ou traitement audio trop long (débordement DMA) |
| Texte rouge « Erreur init audio » | Échec de l'init DFSDM / horloge PLLSAI2, ou `malloc` du BSP en échec (tas trop petit) |
| LD2 éteinte, « PAUSE » affiché | Enregistrement en pause : appuyer sur SEL |
| Vu-mètres figés à 0 | IT DMA1_Channel4/5 non servies : vérifier les handlers dans `stm32l4xx_it.c` |
| Bloqué dans `HardFault_Handler` | Lire `hfsr`, `cfsr` et `bfar` en debug |

## Licences

Les drivers de STMicroelectronics (HAL, CMSIS, BSP, composants, polices) sont soumis à leurs licences respectives. Les fichiers `LICENSE.txt` se trouvent dans les dossiers correspondants sous `Drivers/` et `Utilities/`.
