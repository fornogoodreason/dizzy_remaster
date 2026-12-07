/* dizzy_lang_rando.h: the randomizer's messages and hints in French, German, Spanish and
 * Italian (English is in dizzy_rando.c and the world tables). Index 0-3 = the game's language
 * ($801E) minus 1. Written for the message font: no accented capitals, no ß, ì, ò, î, û; no
 * hyphen, colon or double quote (they draw blank); no word over 13 letters (the boxes next to
 * a portrait are 13 columns wide and there is no hyphenation). Included by dizzy_rando.c only. */
#ifndef DIZZY_LANG_RANDO_H
#define DIZZY_LANG_RANDO_H

/* hint sentences: %s = the item (H_LOC only), then the area phrase */
static const char *const k_tr_hint[4][3] = {
    { "Cherche %s %s.", "Ne perds pas ton temps %s. Il n'y a rien d'utile.", "Quelque chose d'important est caché %s." },
    { "Suche %s %s.", "Such nicht %s. Dort ist nichts für dich.", "Etwas Wichtiges ist %s versteckt." },
    { "Busca %s %s.", "No pierdas el tiempo %s. Allí no hay nada que necesites.", "Algo importante está escondido %s." },
    { "Cerca %s %s.", "Non perdere tempo %s. Non c'è niente che ti serve.", "Qualcosa di importante è nascosto %s." },
};

/* the areas, with their preposition (k_rw_area_name's order) */
static const char *const k_tr_area[4][14] = {
    { "dans le bas du village", "dans le haut du village", "dans la campagne", "aux chutes de Cristal", "dans les Prairies",
      "autour de la baie de Carber", "dans les mines de diamants", "à Keldor", "au cimetière", "sur le bateau pirate",
      "dans les nuages", "dans la grotte souterraine", "au château des trolls", "au château de Zaks" },
    { "im unteren Dorf", "im oberen Dorf", "auf dem Land", "am Wasserfall", "im Grasland",
      "rund um die Carber Bucht", "in den Diamantminen", "in Keldor", "auf dem Friedhof", "auf dem Piratenschiff",
      "in den Wolken", "in der tiefen Höhle", "im Schloss der Trolle", "in Zaks Schloss" },
    { "en el pueblo bajo", "en el pueblo alto", "en el campo", "en las cascadas de Cristal", "en las Praderas",
      "por la bahía de Carber", "en las minas de diamantes", "en Keldor", "en el cementerio", "en el barco pirata",
      "en las nubes", "en la cueva subterránea", "en el castillo de los trolls", "en el castillo de Zaks" },
    { "nel villaggio basso", "nel villaggio alto", "in campagna", "alle cascate di Cristallo", "nelle Praterie",
      "intorno alla baia di Carber", "nelle miniere di diamanti", "a Keldor", "nel cimitero", "sulla nave pirata",
      "tra le nuvole", "nella grotta sotterranea", "nel castello dei troll", "nel castello di Zaks" },
};

/* the items by record (0 = not in the pool: never hinted); German in the accusative */
static const char *const k_tr_item[4][62] = {
    { [0] = "la clé de Dizzy", [1] = "la planche", [2] = "la clé de l'ascenseur du sol", [3] = "le désherbant",
      [4] = "la clé de Denzil", [5] = "la clé de Daisy", [6] = "la cage", [7] = "la clé de Dozy", [8] = "la corde",
      [9] = "la clé de Grand Dizzy", [10] = "le champignon", [11] = "la clé anglaise", [12] = "le coffre au trésor",
      [13] = "la clé de l'ascenseur de Denzil", [14] = "la clé de Dora", [15] = "la clé de Dylan",
      [16] = "la clé de l'ascenseur de Grand Dizzy", [17] = "la clé de l'ascenseur de Dylan", [18] = "le tonneau de rhum",
      [19] = "la pioche", [20] = "le scaphandre", [21] = "le sac de sel", [22] = "la grande pièce d'or", [24] = "le parapluie",
      [27] = "un parchemin magique", [28] = "un sac de pièces d'or", [29] = "le jambon cuit", [30] = "la paille",
      [31] = "la plante étoile", [32] = "l'allumette", [33] = "le trèfle d'or", [34] = "les cymbales", [35] = "la hache",
      [36] = "un parchemin magique", [37] = "le pied de biche", [38] = "la dynamite", [39] = "la roue du treuil",
      [40] = "la manivelle", [41] = "le poids d'une tonne", [42] = "la bouteille vide", [43] = "la pelle",
      [44] = "la clé du crâne", [45] = "un parchemin magique", [46] = "la recette", [51] = "le pont de corde en kit",
      [54] = "le seau vide", [57] = "un parchemin magique", [59] = "un parchemin magique", [61] = "un sac de pièces d'or" },
    { [0] = "Dizzys Schlüssel", [1] = "die Planke", [2] = "den Schlüssel für den Bodenlift", [3] = "das Unkrautgift",
      [4] = "Denzils Schlüssel", [5] = "Daisys Schlüssel", [6] = "den Käfig", [7] = "Dozys Schlüssel", [8] = "das Seil",
      [9] = "Grand Dizzys Schlüssel", [10] = "den Pilz", [11] = "das Werkzeug", [12] = "die Schatztruhe",
      [13] = "den Schlüssel für Denzils Lift", [14] = "Doras Schlüssel", [15] = "Dylans Schlüssel",
      [16] = "den Schlüssel für Grand Dizzys Lift", [17] = "den Schlüssel für Dylans Lift", [18] = "das Fass Rum",
      [19] = "die Spitzhacke", [20] = "das Tauchgerät", [21] = "den Sack Salz", [22] = "die grosse Goldmünze", [24] = "den Regenschirm",
      [27] = "eine Schriftrolle", [28] = "einen Beutel Goldmünzen", [29] = "den Schinken", [30] = "das Stroh",
      [31] = "die Sternpflanze", [32] = "das Streichholz", [33] = "den Goldklee", [34] = "die Becken", [35] = "die Axt",
      [36] = "eine Schriftrolle", [37] = "die Brechstange", [38] = "das Dynamit", [39] = "das Windenrad",
      [40] = "die Kurbel", [41] = "das Gewicht von einer Tonne", [42] = "die leere Flasche", [43] = "den Spaten",
      [44] = "den Schlüssel mit dem Schädel", [45] = "eine Schriftrolle", [46] = "das Rezept", [51] = "den Bausatz für die Brücke",
      [54] = "den leeren Eimer", [57] = "eine Schriftrolle", [59] = "eine Schriftrolle", [61] = "einen Beutel Goldmünzen" },
    { [0] = "la llave de Dizzy", [1] = "el tablón", [2] = "la llave del ascensor del suelo", [3] = "el herbicida",
      [4] = "la llave de Denzil", [5] = "la llave de Daisy", [6] = "la jaula", [7] = "la llave de Dozy", [8] = "la cuerda",
      [9] = "la llave de Grand Dizzy", [10] = "la seta", [11] = "la llave inglesa", [12] = "el cofre del tesoro",
      [13] = "la llave del ascensor de Denzil", [14] = "la llave de Dora", [15] = "la llave de Dylan",
      [16] = "la llave del ascensor de Grand Dizzy", [17] = "la llave del ascensor de Dylan", [18] = "el barril de ron",
      [19] = "el pico", [20] = "la escafandra", [21] = "la bolsa de sal", [22] = "la moneda de oro grande", [24] = "el paraguas",
      [27] = "un pergamino mágico", [28] = "una bolsa de monedas de oro", [29] = "el jamón cocido", [30] = "la paja",
      [31] = "la planta estrella", [32] = "la cerilla seca", [33] = "el trébol de oro", [34] = "los platillos", [35] = "el hacha",
      [36] = "un pergamino mágico", [37] = "la palanca", [38] = "la dinamita", [39] = "la rueda del torno",
      [40] = "la manivela", [41] = "el peso de una tonelada", [42] = "la botella vacía", [43] = "la pala",
      [44] = "la llave calavera", [45] = "un pergamino mágico", [46] = "la receta", [51] = "el puente colgante",
      [54] = "el cubo vacío", [57] = "un pergamino mágico", [59] = "un pergamino mágico", [61] = "una bolsa de monedas de oro" },
    { [0] = "la chiave di Dizzy", [1] = "l'asse", [2] = "la chiave per l'ascensore di terra", [3] = "il diserbante",
      [4] = "la chiave di Denzil", [5] = "la chiave di Daisy", [6] = "la gabbia", [7] = "la chiave di Dozy", [8] = "la corda",
      [9] = "la chiave di Grand Dizzy", [10] = "il fungo", [11] = "la chiave inglese", [12] = "il forziere",
      [13] = "la chiave per l'ascensore di Denzil", [14] = "la chiave di Dora", [15] = "la chiave di Dylan",
      [16] = "la chiave per l'ascensore di Grand Dizzy", [17] = "la chiave per l'ascensore di Dylan", [18] = "il barile di rum",
      [19] = "il piccone", [20] = "il respiratore", [21] = "il sacco di sale", [22] = "la grande moneta d'oro", [24] = "l'ombrello",
      [27] = "una pergamena magica", [28] = "una borsa di monete d'oro", [29] = "il prosciutto", [30] = "la paglia",
      [31] = "la pianta stella", [32] = "il fiammifero", [33] = "il trifoglio d'oro", [34] = "i piatti", [35] = "l'ascia",
      [36] = "una pergamena magica", [37] = "il piede di porco", [38] = "la dinamite", [39] = "la ruota dell'argano",
      [40] = "la manovella", [41] = "il peso da una tonnellata", [42] = "la bottiglia vuota", [43] = "la vanga",
      [44] = "la chiave del teschio", [45] = "una pergamena magica", [46] = "la ricetta", [51] = "il ponte di corda",
      [54] = "il secchio vuoto", [57] = "una pergamena magica", [59] = "una pergamena magica", [61] = "una borsa di monete d'oro" },
};

/* the lines before a hint, in k_lines' order: the full one and the short one */
static const char *const k_tr_line[4][14][2] = {
    { { "Grand Dizzy tousse dans son lit.", "" },
      { "Le remède agit! Grand Dizzy te donne l'oeuf d'or.", "Tu reçois l'oeuf d'or." },
      { "Grand Dizzy caresse sa barbe.", "" },
      { "Dylan soupire, il cherche encore Pogie.", "" },
      { "Super! Dylan te donne la vache naine.", "Tu reçois la vache naine." },
      { "Dylan sourit, tranquille.", "" },
      { "Dozy marmonne en dormant.", "" },
      { "Les cymbales réveillent Dozy! Il te donne son tapis.", "Tu reçois le tapis." },
      { "Dozy bâille.", "" },
      { "Denzil grelotte dans la glace.", "" },
      { "Denzil est libre! Il te donne ses palmes.", "Tu reçois les palmes." },
      { "Denzil sourit.", "" },
      { "La grenouille coasse. C'est Dora!", "" },
      { "Dora est redevenue elle même! Le prince te donne son arbalète.", "Tu reçois l'arbalète." } },
    { { "Grand Dizzy keucht im Bett.", "" },
      { "Die Medizin wirkt! Grand Dizzy gibt dir das goldene Ei.", "Du bekommst das goldene Ei." },
      { "Grand Dizzy streicht seinen Bart.", "" },
      { "Dylan seufzt, er sucht immer noch Pogie.", "" },
      { "Stark! Dylan gibt dir die Zwergkuh.", "Du bekommst die Zwergkuh." },
      { "Dylan lächelt friedlich.", "" },
      { "Dozy murmelt im Schlaf.", "" },
      { "Die Becken wecken Dozy! Er gibt dir seinen Teppich.", "Du bekommst den Teppich." },
      { "Dozy gähnt.", "" },
      { "Denzil zittert im Eis.", "" },
      { "Denzil ist frei! Er gibt dir seine Flossen.", "Du bekommst die Flossen." },
      { "Denzil grinst.", "" },
      { "Der Frosch quakt. Es ist Dora!", "" },
      { "Dora ist wieder sie selbst! Der Prinz gibt dir seine Armbrust.", "Du bekommst die Armbrust." } },
    { { "Grand Dizzy tose en su cama.", "" },
      { "¡La medicina funciona! Grand Dizzy te da el huevo de oro.", "Recibes el huevo de oro." },
      { "Grand Dizzy se acaricia la barba.", "" },
      { "Dylan suspira, sigue buscando a Pogie.", "" },
      { "¡Genial! Dylan te da la vaca enana.", "Recibes la vaca enana." },
      { "Dylan sonríe tranquilo.", "" },
      { "Dozy murmura en sueños.", "" },
      { "¡Los platillos despiertan a Dozy! Te da su alfombra.", "Recibes la alfombra." },
      { "Dozy bosteza.", "" },
      { "Denzil tiembla dentro del hielo.", "" },
      { "¡Denzil está libre! Te da sus aletas.", "Recibes las aletas." },
      { "Denzil sonríe.", "" },
      { "La rana croa. ¡Es Dora!", "" },
      { "¡Dora vuelve a ser ella! El príncipe te da su ballesta.", "Recibes la ballesta." } },
    { { "Grand Dizzy tossisce a letto.", "" },
      { "La medicina funziona! Grand Dizzy ti dà l'uovo d'oro.", "Ricevi l'uovo d'oro." },
      { "Grand Dizzy si liscia la barba.", "" },
      { "Dylan sospira, cerca ancora Pogie.", "" },
      { "Forte! Dylan ti dà la mucca nana.", "Ricevi la mucca nana." },
      { "Dylan sorride tranquillo.", "" },
      { "Dozy borbotta nel sonno.", "" },
      { "I piatti svegliano Dozy! Ti dà il suo tappeto.", "Ricevi il tappeto." },
      { "Dozy sbadiglia.", "" },
      { "Denzil trema nel ghiaccio.", "" },
      { "Denzil è libero! Ti dà le sue pinne.", "Ricevi le pinne." },
      { "Denzil sorride.", "" },
      { "La rana gracida. E' Dora!", "" },
      { "Dora è di nuovo lei! Il principe ti dà la sua balestra.", "Ricevi la balestra." } },
};

/* the opening story */
static const char *const k_tr_story[4] = {
    "Zaks a jeté son sort le plus malicieux! Dans un éclair violet, tout le pays a été dispersé et mélangé. "
    "Rien n'est à sa place, et même la clé de Dizzy a disparu. Dizzy doit fouiller chaque recoin du monde "
    "pour trouver ce qu'il lui faut et sauver Daisy!",
    "Zaks hat seinen frechsten Zauber gewirkt! Mit einem violetten Blitz wurde alles im Land verstreut und "
    "durcheinander gebracht. Nichts ist, wo es sein sollte, und sogar Dizzys eigener Schlüssel ist weg. "
    "Dizzy muss jeden Winkel der Welt absuchen, um alles zu finden und Daisy zu retten!",
    "¡Zaks ha lanzado su hechizo más travieso! Con un rayo morado, todo en el país quedó esparcido y "
    "revuelto. Nada está en su sitio, y hasta la llave de Dizzy ha desaparecido. ¡Dizzy debe buscar en cada "
    "rincón del mundo para encontrar lo que necesita y rescatar a Daisy!",
    "Zaks ha lanciato il suo incantesimo più birichino! Con un lampo viola, tutto nel paese è stato sparso e "
    "mescolato. Niente è al suo posto, e anche la chiave di Dizzy è sparita. Dizzy deve cercare in ogni angolo "
    "del mondo per trovare quello che gli serve e salvare Daisy!",
};

#endif
