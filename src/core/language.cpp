#include "core.h"

namespace eve {
Result<Language> Language::parse(std::string_view name) {
    if (name == "auto") return Language{};
    if (name == "en") return Language{MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US)};
    if (name == "fr") return Language{MAKELANGID(LANG_FRENCH, SUBLANG_FRENCH)};
    return fail("Expected language auto, en or fr", E_INVALIDARG);
}

std::wstring Language::locale() const {
    wchar_t name[LOCALE_NAME_MAX_LENGTH]{};
    if (!LCIDToLocaleName(MAKELCID(id, SORT_DEFAULT), name, ARRAYSIZE(name), 0)) {
        log("Cannot resolve Windows UI locale; using the interface language");
        return french() ? L"fr-FR" : L"en-US";
    }
    return name;
}

namespace {
using Translation = std::pair<std::wstring_view, std::wstring_view>;
// New strings live in per-area files (src/core/i18n/*.inc): one `{L"English", L"Français"},` entry per line.
constexpr Translation kTranslations[]{
        {L"Handler", L"Gestionnaire"},
        {L"Comment", L"Commentaire"},
        {L"Channels", L"Canaux"},
        {L"channel", L"canal"},
        {L"channels", L"canaux"},
        {L"Lines", L"Lignes"},
        {L"line", L"ligne"},
        {L"lines", L"lignes"},
        {L"Columns", L"Colonnes"},
        {L"column", L"colonne"},
        {L"columns", L"colonnes"},
        {L"Encoding", L"Encodage"},
        {L"vertices", L"sommets"},
        {L"bbox", L"boîte englobante"},
        {L"RAW preview", L"Aperçu RAW"},
        {L"Blocked", L"Interdites"},
        {L"Disabled", L"Désactivées"},
        {L"Enabled", L"Activées"},
        {L"Stubs (not registered)", L"Formats réservés (non inscrits)"},
        {L"Windows display language", L"Langue d’affichage de Windows"},
        {L"Interface language", L"Langue de l’interface"},
        {L"Configuration", L"Configuration"},
        {L"Usage", L"Utilisation"},
        {L"Windows error", L"Erreur Windows"},
        {L"Show configuration and active formats", L"Afficher la configuration et les formats actifs"},
        {L"List eligible and excluded extensions", L"Lister les extensions admissibles et exclues"},
        {L"Show file properties", L"Afficher les propriétés du fichier"},
        {L"Export a thumbnail", L"Exporter une vignette"},
        {L"Export the preview pane image", L"Exporter l’image du volet de prévisualisation"},
        {L"Write the file-type icons", L"Écrire les icônes de type de fichier"},
        {L"Time the thumbnail and the preview of each file", L"Mesurer la vignette et l’aperçu de chaque fichier"},
        {L"Show the version", L"Afficher la version"},
        {L"Expected a number of runs between 1 and 1000 after --runs", L"Nombre d’exécutions entre 1 et 1000 attendu après --runs"},
        {L"Start the preview at row N", L"Commencer l’aperçu à la ligne N"},
        {L"Draw the page for a pane of that size", L"Dessiner la page pour un volet de cette taille"},
        {L"Expected a pane size like 800x600 after --view", L"Taille de volet attendue après --view, par exemple 800x600"},
        {L"Expected a DPI between 48 and 480 after --dpi", L"Résolution entre 48 et 480 ppp attendue après --dpi"},
        {L"Folder previews are disabled in config.json", L"Les aperçus de dossiers sont désactivés dans config.json"},
        {L"Expected theme light, dark or auto", L"Thème attendu : light, dark ou auto"},
        {L"Expected folders true or false", L"true ou false attendu pour folders"},
        {L"Visible rows", L"Lignes affichées"},
        {L"Expected a row number after --first", L"Numéro de ligne attendu après --first"},
        {L"Expected language auto, en or fr", L"Langue attendue : auto, en ou fr"},
        {L"Unsupported, blocked or disabled extension", L"Extension non prise en charge, interdite ou désactivée"},
        {L"Expected PNG output and a size between 1 and 2048", L"Sortie PNG et taille entre 1 et 2048 attendues"},
        {L"Stream range exceeds limit", L"Plage de lecture hors limites"},
        {L"Seek failed", L"Échec du positionnement dans le flux"},
        {L"Short stream read", L"Lecture incomplète du flux"},
        {L"Missing stream", L"Flux manquant"},
        {L"Cannot determine stream length", L"Impossible de déterminer la longueur du flux"},
        {L"Empty stream or stream too large", L"Flux vide ou trop volumineux"},
        {L"Cannot open file", L"Impossible d’ouvrir le fichier"},
        {L"Invalid memory size", L"Taille mémoire non valide"},
        {L"Cannot create memory stream", L"Impossible de créer le flux mémoire"},
        {L"Cannot access config.json", L"Impossible d’accéder à config.json"},
        {L"config.json exceeds 64 KiB", L"config.json dépasse 64 Kio"},
        {L"Expected an object in config.json", L"Un objet JSON est attendu dans config.json"},
        {L"Invalid or forbidden extension setting", L"Paramètre d’extension non valide ou interdit"},
        {L"Unsupported, native or disabled extension", L"Extension non prise en charge, native ou désactivée"},
        {L"Format size limit exceeded", L"Limite de taille du format dépassée"},
        {L"Content does not match extension", L"Le contenu ne correspond pas à l’extension"},
        {L"Truncated UTF-16", L"Flux UTF-16 tronqué"},
        {L"Invalid UTF-8", L"UTF-8 non valide"},
        {L"Cannot decode UTF-8", L"Impossible de décoder le texte UTF-8"},
        {L"Empty or binary text", L"Texte vide ou contenu binaire"},
        {L"No triangles in model", L"Aucun triangle dans le modèle"},
        {L"Invalid, oversized or unsupported mesh", L"Maillage non valide, trop grand ou non pris en charge"},
        {L"Degenerate mesh", L"Maillage dégénéré"},
        {L"Mesh overdraw limit exceeded", L"Limite de superposition du maillage dépassée"},
        {L"No embedded CR3 thumbnail in prefix", L"Aucune vignette dans l’en-tête CR3"},
        {L"No embedded EXIF JPEG", L"Aucune image JPEG intégrée aux données EXIF"},
        {L"Invalid embedded JPEG size", L"Taille du JPEG intégré non valide"},
        {L"Invalid JPEG reference", L"Référence JPEG non valide"},
        {L"Invalid SVGZ header", L"En-tête SVGZ non valide"},
        {L"Reserved gzip flags", L"Indicateurs gzip réservés"},
        {L"Invalid or oversized SVGZ", L"SVGZ non valide ou trop grand"},
        {L"Corrupt SVGZ payload", L"Données SVGZ corrompues"},
        {L"SVG exceeds 4 MiB", L"Le SVG dépasse 4 Mio"},
        {L"Unsupported SVG element or complexity", L"Élément SVG non pris en charge ou trop complexe"},
        {L"External SVG reference", L"Référence SVG externe"},
        {L"Invalid SVG viewBox", L"Attribut viewBox du SVG non valide"},
        {L"Invalid SVG XML", L"XML du SVG non valide"},
        {L"Invalid SVG target size", L"Taille de sortie SVG non valide"},
        {L"Truncated QOI", L"QOI tronqué"},
        {L"Invalid QOI header", L"En-tête QOI non valide"},
        {L"Missing QOI opcode", L"Code opération QOI manquant"},
        {L"Short QOI pixel", L"Pixel QOI incomplet"},
        {L"Short QOI luma", L"Luminance QOI incomplète"},
        {L"QOI run exceeds image", L"Séquence QOI hors image"},
        {L"Unexpected QOI payload", L"Données QOI inattendues"},
        {L"Invalid PBM header", L"En-tête PBM non valide"},
        {L"Short PBM payload", L"Données PBM incomplètes"},
        {L"Invalid PBM pixel", L"Pixel PBM non valide"},
        {L"Short PSB header", L"En-tête PSB incomplet"},
        {L"Expected 8-bit RGB PSB", L"PSB RVB 8 bits attendu"},
        {L"Invalid PSB section", L"Section PSB non valide"},
        {L"Invalid PSB layer size", L"Taille de calque PSB non valide"},
        {L"Missing PSB composite", L"Image composite PSB manquante"},
        {L"Unsupported PSB compression", L"Compression PSB non prise en charge"},
        {L"Short PSB row table", L"Table des lignes PSB incomplète"},
        {L"Truncated PSB row", L"Ligne PSB tronquée"},
        {L"Bad PSB run", L"Séquence PSB non valide"},
        {L"Incomplete PSB row", L"Ligne PSB incomplète"},
        {L"Invalid PIC header", L"En-tête PIC non valide"},
        {L"Invalid PIC dimensions", L"Dimensions PIC non valides"},
        {L"Bad PIC packet", L"Paquet PIC non valide"},
        {L"Short PIC stream", L"Flux PIC incomplet"},
        {L"Short PIC run", L"Séquence PIC incomplète"},
        {L"Invalid PIC run", L"Séquence PIC non valide"},
        {L"Truncated PIC sample", L"Échantillon PIC tronqué"},
        {L"Unsupported raster header or dimensions", L"En-tête ou dimensions de l’image non pris en charge"},
        {L"Raster decode failed", L"Échec du décodage de l’image"},
        {L"Files", L"Fichiers"},
        {L"Folders", L"Dossiers"},
        {L"Uncompressed size", L"Taille décompressée"},
        {L"file", L"fichier"},
        {L"files", L"fichiers"},
        {L"folder", L"dossier"},
        {L"folders", L"dossiers"},
        {L"encrypted entry", L"entrée chiffrée"},
        {L"encrypted entries", L"entrées chiffrées"},
        {L"more items", L"éléments de plus"},
        {L"Empty archive", L"Archive vide"},
        {L"B", L"o"},
        {L"KiB", L"Kio"},
        {L"MiB", L"Mio"},
        {L"GiB", L"Gio"},
        {L"TiB", L"Tio"},
        {L"Invalid ZIP archive", L"Archive ZIP non valide"},
        {L"Invalid ZIP64 locator", L"Localisateur ZIP64 non valide"},
        {L"Invalid ZIP64 record", L"Enregistrement ZIP64 non valide"},
        {L"Archive index too large", L"Index de l’archive trop volumineux"},
        {L"Invalid or unsupported ZIP archive", L"Archive ZIP non valide ou non prise en charge"},
        {L"Invalid ZIP entry", L"Entrée ZIP non valide"},
        {L"image", L"image"},
        {L"images", L"images"},
        {L"No supported image in icon file", L"Aucune image prise en charge dans le fichier d’icône"},
        {L"Invalid or unsupported icon file", L"Fichier d’icône non valide ou non pris en charge"},
        {L"Invalid or unsupported image", L"Image non valide ou non prise en charge"},
        {L"No WIC codec is installed for this format", L"Aucun codec WIC n’est installé pour ce format"},
        {L"Truncated farbfeld", L"Farbfeld tronqué"},
        {L"Invalid farbfeld header", L"En-tête farbfeld non valide"},
        {L"Archive is too complex", L"Archive trop complexe"},
#include "i18n/shell.inc"
#include "i18n/archive_core.inc"
#include "i18n/archive_lzma.inc"
#include "i18n/archive_stream.inc"
#include "i18n/documents.inc"
#include "i18n/containers.inc"
#include "i18n/images.inc"
#include "i18n/raw_codecs.inc"
#include "i18n/model_extra.inc"
#include "i18n/scene.inc"
#include "i18n/toolpath.inc"
#include "i18n/assets.inc"
#include "i18n/data.inc"
#include "i18n/text_extra.inc"
#include "i18n/structured.inc"
#include "i18n/rich.inc"
#include "i18n/sheet.inc"
#include "i18n/dump.inc"
#include "i18n/binfo.inc"
#include "i18n/chm.inc"
#include "i18n/folder.inc"
#include "i18n/media.inc"
};
}

std::span<const Translation> Language::translations() noexcept { return kTranslations; }

std::wstring_view Language::text(std::wstring_view english) const noexcept {
    if (!french()) return english;
    for (const auto& [source, target] : kTranslations)
        if (source == english) return target;
    return english;
}
}
