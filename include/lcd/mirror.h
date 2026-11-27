//
// mirror.h
//
// mt32-pi - A baremetal MIDI synthesizer for Raspberry Pi
//
// This file is part of mt32-pi.
//
// mt32-pi is free software: you can redistribute it and/or modify it under the
// terms of the GNU General Public License as published by the Free Software
// Foundation, either version 3 of the License, or (at your option) any later
// version.
//
// mt32-pi is distributed in the hope that it will be useful, but WITHOUT ANY
// WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
// FOR A PARTICULAR PURPOSE. See the GNU General Public License for more
// details.
//
// You should have received a copy of the GNU General Public License along with
// mt32-pi. If not, see <http://www.gnu.org/licenses/>.
//

#ifndef _lcd_mirror_h
#define _lcd_mirror_h

/* S278 (2026-11-26) — CADENCE MINIMALE DES TRAMES COMPLÈTES DU MIROIR MiSTer.
 *
 * Le cœur ne sait reconstruire son miroir que depuis UNE trame complète : une
 * trame 128x64 fait 1025 octets, soit 1025 x 9 / 100 kHz ≈ 92 ms de bus I²C
 * bloquant, alors que l'UI redessine toutes les 32 ms (LCDUpdatePeriodMillis).
 * Un écran ANIMÉ (barres de niveau) demandait donc une trame impossible à
 * servir en continu : le bus restait occupé, le lien de contrôle `0x45` qui le
 * partage prenait des erreurs de lecture (`mister_read_errors`), et l'unité
 * pouvait devenir instable au point de perdre son FTP.
 *
 * 200 ms ⇒ ~46 % du bus au pire (~5 trames/s) : assez pour l'OSD et pour
 * suivre un curseur, volontairement incapable de saturer le lien.  Un écran
 * statique reste à coût nul (le diff de trame est conservé).
 *
 * La constante vit dans son propre en-tête parce que `mt32pi-status.txt` la
 * publie (`mirror_interval_ms`) : c'est le seul moyen de PROUVER qu'un kernel
 * reconstruit tourne vraiment sur la carte, le champ `version=` dérivant de
 * git et ne changeant pas sur un simple rebuild. */
static constexpr unsigned MisterMirrorIntervalMillis = 200;

#endif
