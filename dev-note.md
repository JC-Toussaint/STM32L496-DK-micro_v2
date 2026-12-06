# Notes de développement — STM32L496-DK-micro_v2

Carte : **32L496GDISCOVERY** (STM32L496AGI6, Cortex-M4F 80 MHz, 1 Mo de flash, 320 Ko de RAM)
Outils : STM32CubeIDE 2.1.1, GCC 14.3, firmware STM32Cube L4 V1.18.2 (HAL et drivers BSP)
Projet de référence : `../STM32L496-DK-micro_v1` (lui-même dérivé de `../STM32F7308-DK-micro_v1`)

**v2** : l'application utilise la **PSRAM externe de 1 Mo** de la carte. Elle la teste au démarrage, y enregistre en continu les 2 micros dans un anneau d'environ 16 s, puis relit cet anneau pour afficher un chronogramme. L'enregistrement peut être figé avec le joystick et exporté en WAV (voir §6). Les sections 3 à 5 (micros, horloges, écran) sont inchangées par rapport à la v1.

### État de validation sur carte (décembre 2026)

| Fonction | État |
|---|---|
| Écran « Hello World! » et vu-mètres des 2 micros | ✅ Validé |
| Init FMC et test complet de la PSRAM (« PSRAM 1024 Ko OK ») | ✅ Validé, après abandon de `BSP_SRAM_Init()` (voir §6) |
| Enregistrement en anneau et chronogramme relu depuis la PSRAM | ✅ Validé |
| Pause / reprise par le bouton SEL du joystick | ✅ Validé |
| Export WAV (`dump binary memory` + `scripts/psram_to_wav.py`) | ⏳ Pas encore testé sur carte. Script vérifié seulement sur un dump fabriqué |

## 1. Ce que fait le programme

- Affiche **« Hello World! »** sur l'écran 240×240 (contrôleur ST7789H2, piloté par le FMC).
- Lit les **2 micros MEMS** de la carte (MP34DT01, gauche et droite) avec le **DFSDM**, à **16 kHz**, en DMA circulaire.
- Affiche **2 vu-mètres** (M1 = gauche, M2 = droite) avec la valeur crête de chaque micro.
- **v2** : teste la PSRAM, puis copie chaque bloc audio de 16 ms dans un **anneau de 16,3 s en PSRAM**.
- **v2** : affiche un **chronogramme** de l'enveloppe des 16 s, relu depuis la PSRAM. Une colonne vaut 80 ms, et un curseur blanc marque la position d'écriture.
- **v2** : le bouton **SEL du joystick** met en pause ou relance l'enregistrement. LD2 est allumée pendant l'enregistrement.

Écran (de haut en bas) : titre, sous-titre, état de la PSRAM, 2 vu-mètres, ligne d'état (`ENREG`/`PAUSE` et durée enregistrée), chronogramme (M1 en vert en haut, M2 en cyan en bas).

## 2. Organisation du code

| Fichier | Rôle |
|---|---|
| `Core/Src/main.c` | Horloges + application (dans les blocs `USER CODE`) |
| `Core/Src/stm32l4xx_it.c` | Handlers `DMA1_Channel4_IRQHandler` et `DMA1_Channel5_IRQHandler` (audio), diagnostic du HardFault |
| `Core/Src/stm32l4xx_hal_msp.c` | `HAL_MspInit` seul : les autres MSP (DFSDM, SAI, FMC, I2C2) sont dans le BSP |
| `Core/Inc/stm32l4xx_hal_conf.h` | Modules HAL activés : CORTEX, DFSDM, DMA, EXTI, FLASH, GPIO, I2C, PWR, RCC, SAI, SRAM, TIM |
| `STM32L496AGIX_FLASH.ld` | Script de linker ST, avec un tas de 8 Ko et une pile de 4 Ko |
| `Drivers/BSP/STM32L496G-Discovery/` | `discovery` (LED, joystick, I2C2, bus FMC de l'écran), `lcd`, `io` (MFX), `audio` |
| `scripts/psram_to_wav.py` | Conversion d'un dump de la PSRAM en fichier WAV stéréo (v2) |
| `Drivers/BSP/Components/` | `st7789h2` (écran), `mfxstm32l152` (expandeur d'E/S), `cs42l51` (codec, référencé par le BSP audio), `Common` |
| `Utilities/Fonts/` | Polices du BSP, **incluses par `stm32l496g_discovery_lcd.c`**. Ne pas les ajouter à la compilation, sinon les symboles sont définis deux fois. |

Fonctions principales de `main.c` :
- `SystemClock_Config()` : MSI 8 MHz → PLL → 80 MHz (voir §4).
- `App_LCD_Init()` : initialise l'écran (et le MFX), puis dessine le texte et les cadres.
- `App_Mic_Init()` : initialise le DFSDM, enregistre les callbacks, puis lance l'enregistrement DMA.
- `App_Mic_ProcessHalf()` : **c'est là qu'on ajoute son propre traitement audio** (appelée sous interruption tous les 256 échantillons, soit 16 ms).
- `App_LCD_DrawLevels()` : dessine les vu-mètres, depuis la boucle principale.
- v2, `App_Rec_Init()` : appelle `App_PSRAM_Init()` (init FMC NE2 par `App_PSRAM_FMC_Init()`, puis test), dimensionne l'anneau et le chronogramme, puis écrit l'en-tête.
- v2, `App_Rec_Store()` : copie un demi-buffer dans l'anneau. Elle est appelée sous IT depuis `App_Mic_ProcessHalf()`.
- v2, `App_Plot_Update()` / `App_Plot_Column()` : relisent en PSRAM les blocs d'une colonne terminée et la tracent, depuis la boucle principale.
- v2, `App_Joy_Poll()` : scrute le bouton SEL et bascule pause/enregistrement (`App_Rec_SetPaused()`).

Ordre d'initialisation : LED2 → écran (MFX + FMC NE1) → PSRAM (FMC NE2) → joystick → micros. La PSRAM doit être prête avant le premier bloc audio, puisque l'IT y écrit.
- `BSP_ErrorHandler()` : remplace la version `__weak` du BSP (LD2 clignote, IT coupées).

## 3. Les micros (DFSDM)

- Les deux MP34DT01 partagent **la même ligne de données PDM (PC7 = DFSDM1_DATIN3)** et la même horloge (PC2 = DFSDM1_CKOUT). Le micro gauche émet sur le front montant, le droit sur le front descendant.
- Le BSP utilise deux canaux DFSDM sur la même broche :
  - canal 3, SPI front montant → filtre 0 → DMA1 Channel4 → **micro gauche (MIC1)** ;
  - canal 2, SPI front descendant (`FOLLOWING_CHANNEL_PINS`) → filtre 1, synchronisé sur le filtre 0 → DMA1 Channel5 → **micro droit (MIC2)**.
- À 16 kHz : horloge micro = 49,14 MHz / 24 = 2,048 MHz, filtre SINC3, suréchantillonnage 128, décalage à droite de 6 bits.
- Le DMA écrit des mots de 32 bits (donnée sur 24 bits dans les bits 31..8) dans deux buffers alloués par **`malloc`** dans `BSP_AUDIO_IN_Record()`. Le BSP les convertit ensuite en `int16` (>> 8 puis saturation) et les entrelace dans `mic_buffer`. Avec 256 trames par demi-buffer, cela fait 2 × 2 Ko de tas. Le tas a été porté à **8 Ko** dans le linker (0x200 à l'origine) : si on agrandit les blocs, il faut l'agrandir aussi.
- **Différence importante avec le BSP F7** : les callbacks ne sont pas des fonctions `__weak` à redéfinir. Il faut les enregistrer avec `BSP_AUDIO_IN_RegisterCallbacks()` ; sinon le BSP remplit `mic_buffer` sans jamais prévenir l'application.
- Le callback n'est appelé qu'une fois **les deux canaux** arrivés au même point (demi-buffer ou buffer plein). Il tourne dans l'IT DMA du dernier canal : il faut y rester bref. Si un canal arrive deux fois avant l'autre, le BSP appelle `BSP_ErrorHandler()`.
- Le BSP **active les IT DMA1_Channel4/5 (priorité 5) sans fournir les handlers**. Ils sont ajoutés dans `stm32l4xx_it.c` et appellent `HAL_DMA_IRQHandler(BSP_AUDIO_hDfsdmLeftFilter.hdmaReg)` (et `Right`). Sans eux, le programme tomberait dans `Default_Handler` dès le premier demi-buffer.
- Pas de réglage de gain logiciel pour les micros numériques (`BSP_AUDIO_IN_SetVolume` n'existe pas dans ce BSP). Pour changer le niveau, on peut modifier `RightBitShift` ou appliquer un gain dans `App_Mic_ProcessHalf()`.
- La broche PH1 (MIC_VDD) alimente les micros : le BSP la met à 1 dans `HAL_DFSDM_ChannelMspInit`.
- Pas de D-cache sur le Cortex-M4 : aucune précaution de cohérence de cache pour les buffers DMA.

## 4. Horloges — piège n°1

- `SystemClock_Config()` reprend la config de la démo ST de la carte : **MSI à 8 MHz** (range 7), PLL M=1, N=20, R=2 → **80 MHz**, latence flash 4 WS.
- **Ne pas changer l'entrée PLL de 8 MHz.** Sur la L496, PLLSAI2 partage le diviseur M du PLL principal. Or `AUDIO_SAIPLLConfig()` du BSP règle PLLSAI2 (N=43, P=7) **en supposant une entrée de 8 MHz**, pour obtenir 49,14 MHz sur SAI1. Le DFSDM tire son horloge audio de SAI1. Avec une autre entrée (par exemple les 4 MHz de l'exemple ST `DFSDM_AudioRecord`), la fréquence d'échantillonnage serait fausse.
- La précision du MSI (environ ±1 %) suffit pour des vu-mètres. Pour un traitement exigeant, on peut caler le MSI sur le LSE (mode MSI PLL, `HAL_RCCEx_EnableMSIPLLMode()`).
- Le BSP règle les timings I2C2 pour un SYSCLK de 80 MHz (`DISCOVERY_I2C2_TIMING`). Si on change SYSCLK, il faut les recalculer.

## 5. Écran et expandeur MFX

- `BSP_LCD_Init()` initialise d'abord l'**expandeur d'E/S MFX** (`BSP_IO_Init()`, sur I2C2), qui pilote le reset de l'écran. Il alimente ensuite l'écran (PH0), allume le rétroéclairage (PI0) et configure le FMC (NE1, données 16 bits). Il active aussi **VDDIO2** pour le port G.
- LED **LD2** (verte, PB13) est en GPIO direct : elle marche avant l'init de l'écran, d'où son usage pour le diagnostic. LED **LD1** (orange) passe par le MFX : elle n'est utilisable qu'après `BSP_LCD_Init()`.
- Le BSP LCD a besoin du module HAL **TIM** (variation de rétroéclairage, `BSP_LCD_ScreenDimming*`), même si on ne s'en sert pas.
- Le MSP de l'I2C2 du BSP active les IT I2C2_EV/ER sans handler. Ce n'est pas gênant : le BSP fait des transferts en mode bloquant, qui ne déclenchent pas ces IT.

## 6. PSRAM (v2)

### Matériel

- Composant : **IS66WV51216EBLL-70** (ISSI), une PSRAM asynchrone de 512 K × 16 bits, soit **1 Mo**. Elle s'utilise comme une SRAM : le rafraîchissement est interne et invisible.
- Elle est câblée sur le **FMC, banque 1, NE2 (PG9)** et mappée à **0x64000000–0x640FFFFF**. L'écran est sur NE1 (0x60000000). Les deux partagent le bus de données D0‑D15, NOE/NWE et la ligne A18 (PD13), qui sert de ligne RS à l'écran. Seul le chip select les distingue.
- Bus 16 bits, adresses A0‑A18 (PF0‑5, PF12‑15, PG0‑5, PD11‑13), octets sélectionnés par NBL0/NBL1 (PE0/PE1). Les accès 8 et 32 bits marchent : le FMC les découpe ou les masque.
- **Init faite par l'application** (`App_PSRAM_FMC_Init()`) : GPIO en AF12 avec pull-up, VDDIO2 pour le port G, puis `HAL_SRAM_Init()` en mode A. Timings à 80 MHz : **ADDSET = 4, DATAST = 6, BUSTURN = 1**, soit 50 + 75 ns. Une lecture dure 125 ns, et l'impulsion NWE dure 87 ns pour un composant -70 (tAA = 70 ns). L'exemple ST utilise 5/3 ; on prend plus de marge en écriture, pour un coût négligeable (≈ 90 µs par bloc au lieu de 60).
- **Pourquoi pas `BSP_SRAM_Init()`** (`stm32l496g_discovery_sram.c`) : la première version l'utilisait, et l'écran affichait « PSRAM : erreur @0x64000000 » sur la carte.
  - Ce driver n'est appelé par aucun exemple ni aucune démo ST de la carte : seul l'exemple `FMC_SRAM`, qui fait sa propre init, a été validé.
  - Il laisse `AddressHoldTime`, `CLKDivision` et `DataLatency` à 0. Or `FMC_NORSRAM_Timing_Init()` écrit `(CLKDivision - 1)` et `(DataLatency - 2)` : BTR2 reçoit 0xFFF00000 en plus (CLKDIV, DATLAT, ACCMOD et bits réservés à 1).
  - Sa constante `SRAM_DEVICE_SIZE` (0x80000, commentée « MBytes ») compte en réalité des mots de 16 bits.
  - Le driver a donc été retiré du projet, ainsi que le DMA1_Channel1 qu'il configurait.
- Pas de MPU, pas de cache de données : la PSRAM s'utilise directement par pointeur (`volatile`), sans précaution particulière. La zone 0x60000000 de la carte mémoire par défaut du Cortex-M4 autorise lecture, écriture et exécution.
- Effet de bord : le HAL règle le bit **WFDIS** (FIFO d'écriture du FMC désactivée) dans BCR1, qui est commun à toutes les banques. Les écritures vers l'écran attendent donc la fin de chaque accès. C'est sans effet visible.

### Test au démarrage (`App_PSRAM_Init`)

La première étape qui échoue affiche un diagnostic précis en rouge, sur la ligne d'état PSRAM :

| Étape | Méthode | Message en cas d'échec | Interprétation |
|---|---|---|---|
| 1. Bus de données | Un 1 qui se déplace sur D0‑D15, à l'adresse 0. On écrit le complément à l'adresse 1 pour ne pas relire la valeur restée sur le bus | `PSRAM Dn: ecrit XXXX lu YYYY` | `lu FFFF` ou une valeur figée sur tous les bits : la mémoire ne répond pas (NE2/PG9, NOE, NWE, alimentation). Un seul bit faux : ligne Dn coupée ou en court-circuit |
| 2. Taille | 0x1234 en 0, puis 0xABCD à +512 Ko. Si l'adresse 0 est écrasée, les adresses se replient | — | Taille fixée à 512 Ko (8,2 s) |
| 3. Lignes d'adresse | On écrit aux offsets 2^k (k = 0 à 18, en mots de 16 bits) et on vérifie qu'une écriture ne touche que sa case | `PSRAM Ak: replie sur 0`, `Ak: collee a 0`, `Ak-Aj court-circuit` | Ligne d'adresse défectueuse ou broche FMC reconfigurée par un autre driver |
| 4. Test complet | En mots de 32 bits : `i × 0x9E3779B1 + 0x12345678` à l'indice `i`, puis le complément | `PSRAM @offset: lu/attendu` | Défaut localisé, ou timings trop courts si les erreurs sont aléatoires |

Le test complet dure environ 0,3 s pour 1 Mo. En cas de succès, l'écran affiche « PSRAM 1024 Ko OK - anneau 16.3 s ». En cas d'échec, l'application continue sans enregistrement, et les vu-mètres restent actifs.

### Organisation de la PSRAM

| Adresse | Taille | Contenu |
|---|---|---|
| 0x64000000 | 1 Ko (bloc 0) | En-tête `RecHeader_t` : magic `"PSRM"`, version, fréquence, nb de canaux, trames/bloc, offset des données, taille de l'anneau, bloc d'écriture, nombre de blocs écrits |
| 0x64000400 | 1020 × 1 Ko | **Anneau** : 1 bloc = 1 demi-buffer audio = 256 trames × 2 micros × int16 entrelacés `[M1 M2][M1 M2]…` (16 ms) |
| 0x640FF400 | 3 Ko | Libres |

- L'anneau contient un nombre entier de colonnes du chronogramme : 1023 blocs disponibles → 5 blocs (80 ms) par colonne → 204 colonnes → 1020 blocs = **16,32 s**. Une colonne de l'écran correspond donc toujours aux mêmes adresses en PSRAM. Avec une PSRAM de 512 Ko, le calcul donne 3 blocs par colonne, 170 colonnes et 8,2 s.
- L'en-tête est mis à jour à chaque bloc. Un dump brut de la PSRAM est donc autosuffisant : pas besoin de lire les variables du programme.

### Écriture (sous IT) et lecture (boucle principale)

- `App_Rec_Store()` est appelée dans le callback audio, toutes les 16 ms. Elle copie 1 Ko par le CPU (256 écritures de 32 bits, soit 512 accès FMC), en environ **90 µs, 0,6 % du CPU**. C'est plus simple et plus sûr qu'un DMA lancé depuis l'IT, avec une charge négligeable.
- `App_Plot_Update()` regarde, depuis la boucle principale, si une colonne est complète (`rec_total` avance de 5 blocs). Si oui, elle relit ses 5 Ko en PSRAM, calcule la crête de chaque micro, la convertit en `4·log2` (résolution d'un quart de bit, seuil à 2⁶ pour masquer le bruit de fond) et trace une barre verticale centrée. Elle dessine au plus 4 colonnes par passage, pour garder les vu-mètres fluides.
- Accès concurrents : l'IT (PSRAM, NE2) peut interrompre la boucle principale au milieu d'un accès à l'écran (NE1). Ce n'est pas gênant : le FMC sérialise les accès du CPU, et l'écran ne voit que ceux sur NE1. Le bloc relu par la boucle principale ne peut être réécrit qu'au tour d'anneau suivant, 16 s plus tard.
- Pause (SEL) : `App_Mic_ProcessHalf()` continue de calculer les crêtes, mais n'écrit plus en PSRAM. À la reprise, l'écriture repart de la position courante : l'enregistrement contient alors une coupure.

### Exporter l'enregistrement en WAV

1. Lancer le programme en **Debug**, parler, puis appuyer sur **SEL** (ligne d'état « PAUSE », LD2 éteinte). On peut aussi simplement suspendre l'exécution.
2. Dans la console GDB de CubeIDE (*Debugger Console*), taper :
   ```
   dump binary memory psram.bin 0x64000000 0x64100000
   ```
   Le fichier est créé dans le dossier du projet. On peut aussi passer par la vue *Memory* → *Export*, au format binaire.
3. Convertir le dump :
   ```
   python scripts/psram_to_wav.py psram.bin enregistrement.wav
   ```
   Le script lit l'en-tête et remet les blocs dans l'ordre chronologique, du plus ancien au plus récent. Il écrit un WAV stéréo 16 bits à 16 kHz (gauche = M1, droite = M2).

Lire 1 Mo par le SWD prend quelques secondes.

### Pistes

- Agrandir l'anneau : la PSRAM est déjà presque pleine à 16 kHz. Passer à 8 kHz doublerait la durée, et une compression (ADPCM 4 bits) la quadruplerait.
- Rejouer l'enregistrement sur la sortie audio (codec CS42L51 + SAI1, déjà présents dans le BSP), ou faire du traitement différé (corrélation entre micros, détection d'événements) sur les 16 s en PSRAM.
- Utiliser `BSP_SRAM_WriteData_DMA()` pour décharger le CPU, si le traitement sous IT s'alourdit.

## 7. Pourquoi il n'y a pas de fichier `.ioc`

Le projet F7 avait été généré par CubeMX avec tous les périphériques de la carte, puis il avait fallu désinitialiser ce que le BSP reconfigurait (SAI2, QUADSPI), ouvrir le MPU, etc. Ici, le BSP configure lui-même tout ce dont il a besoin (FMC, I2C2, DFSDM, DMA, GPIO). Le projet est donc construit directement sur la HAL et le BSP, sans CubeMX :

- `.project` et `.cproject` sont dérivés de ceux du projet F7 (MCU `STM32L496AGIx`, FPU `fpv4-sp-d16`, define `STM32L496xx`, chemins L4) ;
- startup (`startup_stm32l496agix.s`), linker, `syscalls.c` et `sysmem.c` viennent du template CubeIDE de la carte dans STM32Cube_FW_L4 V1.18.2 ;
- `system_stm32l4xx.c` et `stm32l4xx_hal_conf.h` viennent des templates CMSIS et HAL.

Si on veut ajouter des périphériques avec CubeMX, le plus simple est de créer un projet CubeMX pour la carte, puis d'y recopier les blocs `USER CODE`, les handlers DMA et le dossier BSP. Il faut alors **désactiver dans CubeMX les périphériques pris en charge par le BSP** (DFSDM, FMC, I2C2), ou les désinitialiser avant d'appeler le BSP comme dans le projet F7.

## 8. Taille

| Config | Flash | RAM statique |
|---|---|---|
| Debug (-O0) | ≈ 60 Ko | ≈ 16 Ko (dont 8 Ko de tas et 4 Ko de pile) |
| Release (-Os) | ≈ 40 Ko | ≈ 16 Ko |

L'anneau d'enregistrement est en PSRAM : il ne prend rien sur les 320 Ko de RAM interne.

Avec 1 Mo de flash, il reste beaucoup de place. Contrairement au F7, la config Debug reste donc en **-O0**, la plus confortable pour le debug.

## 9. Diagnostic

| Symptôme | Cause |
|---|---|
| LD2 clignote vite (100 ms) | Écran non détecté (`BSP_LCD_Init` a échoué) |
| LD2 clignote, plus rien ne répond | `BSP_ErrorHandler` : MFX absent ou I2C2 en défaut, ou bien débordement du traitement audio |
| Texte rouge « Erreur init audio » | `BSP_AUDIO_IN_InitEx` ou `BSP_AUDIO_IN_Record` a échoué (horloge PLLSAI2, DFSDM, `malloc`) |
| Vu-mètres à 0 en permanence | Callbacks non enregistrés, ou handlers DMA1_Channel4/5 absents |
| Message rouge « PSRAM … » | Le test PSRAM a échoué : voir le tableau du §6 (Test au démarrage) pour l'interpréter. L'application continue sans enregistrement |
| « Test PSRAM... » reste affiché | Bloqué pendant l'init FMC ou le test (`Error_Handler` si `HAL_SRAM_Init` échoue) : vérifier en debug |
| Chronogramme vide, ligne d'état absente | La PSRAM est en défaut, ou l'init audio a échoué (`rec_enabled = 0`) |
| SEL sans effet | Joystick non initialisé (`BSP_JOY_Init(JOY_MODE_GPIO)`), ou appui trop court entre deux passages de boucle |
| `psram_to_wav.py` : « En-tête absent » | Le dump ne commence pas à 0x64000000, ou la PSRAM n'a pas été initialisée (carte remise à zéro) |
| Bloqué dans `HardFault_Handler` | Lire `hfsr`, `cfsr` et `bfar` en debug (ou *Window → Show View → Fault Analyzer*) |
