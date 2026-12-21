<?php
/*
 * Teams-to-HDMIOutput-Tool - version archive, update endpoint, download counter and manual
 * Copyright (c) 2026 Reto Haberthuer
 *
 * Layout on the web space:
 *   /donate-url.txt
 *   /Teams-to-HDMIOutput-Tool/index.php, icon.png, manual/*.png, data/ (counter, not public)
 *   /Teams-to-HDMIOutput-Tool/releases/<version>/Teams-to-HDMIOutput-Tool-<version>.exe, RELEASE_NOTES.txt, latest.json
 *     optional: habster-teams-hdmi-output-<module version>.tgz (Bitfocus Companion module)
 *
 * Endpoints:
 *   ?action=latest      newest latest.json (used by the program's update check)
 *   ?download=<version> counts the download and redirects to the installer
 *   ?download=<version>&file=companion  the same for the Companion module of that version
 *   ?notes=<version>    RELEASE_NOTES.txt as plain text
 *   ?support=1          redirects to the URL in /donate-url.txt
 *   ?lang=de|en         page language (default: browser language)
 * Requires PHP 7.4+.
 */
declare(strict_types=1);

const RELEASES_DIR = __DIR__ . '/releases';
const DATA_DIR = __DIR__ . '/data';
const COUNTER_FILE = DATA_DIR . '/downloads.json';
const DONATE_FILE = __DIR__ . '/../donate-url.txt';
const VERSION_RE = '/^\d+\.\d+\.\d+$/';

// ------------------------------------------------------------------ data
function releases(): array
{
    $list = [];
    foreach (glob(RELEASES_DIR . '/*', GLOB_ONLYDIR) ?: [] as $dir) {
        $version = basename($dir);
        if (!preg_match(VERSION_RE, $version) || !is_file("$dir/latest.json")) {
            continue;
        }
        $info = json_decode((string)file_get_contents("$dir/latest.json"), true);
        if (!is_array($info)) {
            continue;
        }
        $info['version'] = $version;
        $file = basename((string)($info['file'] ?? ''));
        $info['file'] = $file;
        $info['exists'] = $file !== '' && is_file("$dir/$file");
        if ($info['exists']) {
            $info['size'] = filesize("$dir/$file");
        }
        // Companion module packaged with this release (newest if there are several)
        $modules = glob("$dir/habster-teams-hdmi-output-*.tgz") ?: [];
        usort($modules, function ($a, $b) { return strnatcmp(basename($a), basename($b)); });
        $info['companion'] = $modules ? basename(end($modules)) : '';
        if ($info['companion'] !== '') {
            $info['companionSize'] = filesize("$dir/{$info['companion']}");
        }
        $list[$version] = $info;
    }
    uksort($list, function ($a, $b) { return version_compare($b, $a); });
    return $list;
}

function counters(): array
{
    if (!is_file(COUNTER_FILE)) {
        return [];
    }
    $data = json_decode((string)file_get_contents(COUNTER_FILE), true);
    return is_array($data) ? $data : [];
}

// counter key: "<version>" for the installer, "companion:<version>" for the Companion module
function countDownload(string $version): void
{
    if (!is_dir(DATA_DIR)) {
        @mkdir(DATA_DIR, 0750, true);
    }
    $fp = @fopen(COUNTER_FILE, 'c+');
    if (!$fp) {
        return; // never block the download because of the counter
    }
    if (flock($fp, LOCK_EX)) {
        $raw = stream_get_contents($fp);
        $data = json_decode($raw ?: '{}', true);
        if (!is_array($data)) {
            $data = [];
        }
        $entry = $data[$version] ?? ['count' => 0, 'last' => null, 'days' => []];
        $entry['count'] = (int)$entry['count'] + 1;
        $entry['last'] = gmdate('c');
        $day = gmdate('Y-m-d');
        $entry['days'][$day] = (int)($entry['days'][$day] ?? 0) + 1;
        $data[$version] = $entry;
        ftruncate($fp, 0);
        rewind($fp);
        fwrite($fp, json_encode($data, JSON_PRETTY_PRINT));
        fflush($fp);
        flock($fp, LOCK_UN);
    }
    fclose($fp);
}

function baseUrl(): string
{
    $https = (!empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off') || (($_SERVER['SERVER_PORT'] ?? '') === '443');
    $dir = rtrim(str_replace('\\', '/', dirname($_SERVER['SCRIPT_NAME'] ?? '/index.php')), '/');
    return ($https ? 'https' : 'http') . '://' . ($_SERVER['HTTP_HOST'] ?? 'www.habster.ch') . $dir;
}

function h($s): string
{
    return htmlspecialchars((string)$s, ENT_QUOTES, 'UTF-8');
}

function fmtSize($bytes): string
{
    return number_format(((float)$bytes) / 1048576, 1) . ' MB';
}

// ------------------------------------------------------------------ endpoints
$releases = releases();

if (($_GET['action'] ?? '') === 'latest') {
    header('Content-Type: application/json; charset=utf-8');
    header('Cache-Control: no-cache, max-age=0');
    header('Access-Control-Allow-Origin: *');
    $latest = null;
    foreach ($releases as $r) {
        if ($r['exists']) { $latest = $r; break; }
    }
    if (!$latest) {
        http_response_code(404);
        echo json_encode(['error' => 'no release']);
        exit;
    }
    $latest['url'] = baseUrl() . '/index.php?download=' . rawurlencode($latest['version']);
    unset($latest['exists']);
    echo json_encode($latest, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE);
    exit;
}

if (isset($_GET['download'])) {
    $v = (string)$_GET['download'];
    $companion = ($_GET['file'] ?? '') === 'companion';
    if (!preg_match(VERSION_RE, $v) || !isset($releases[$v])) {
        http_response_code(404);
        exit('Version not found');
    }
    // only file names found by releases() are ever used, never the request itself
    $file = $companion ? $releases[$v]['companion'] : ($releases[$v]['exists'] ? $releases[$v]['file'] : '');
    if ($file === '') {
        http_response_code(404);
        exit($companion ? 'No Companion module for this version' : 'Version not found');
    }
    countDownload($companion ? "companion:$v" : $v);
    header('Cache-Control: no-store');
    header('Location: ' . baseUrl() . '/releases/' . rawurlencode($v) . '/' . rawurlencode($file), true, 302);
    exit;
}

if (isset($_GET['notes'])) {
    $v = (string)$_GET['notes'];
    $file = RELEASES_DIR . "/$v/RELEASE_NOTES.txt";
    if (!preg_match(VERSION_RE, $v) || !is_file($file)) {
        http_response_code(404);
        exit('Not found');
    }
    header('Content-Type: text/plain; charset=utf-8');
    readfile($file);
    exit;
}

if (isset($_GET['support'])) {
    $url = is_file(DONATE_FILE) ? trim((string)file_get_contents(DONATE_FILE)) : '';
    if (!preg_match('~^https?://~i', $url)) {
        $url = 'https://www.habster.ch/';
    }
    header('Location: ' . $url, true, 302);
    exit;
}

// ------------------------------------------------------------------ language
$lang = $_GET['lang'] ?? '';
if ($lang !== 'de' && $lang !== 'en') {
    $lang = stripos($_SERVER['HTTP_ACCEPT_LANGUAGE'] ?? '', 'de') === 0 ? 'de' : 'en';
}
$T = [
    'de' => [
        'subtitle' => 'Teams-Video direkt über den HDMI-Ausgang des PCs ausspielen, ohne NDI und Konverter.',
        'archive' => 'Versionsarchiv',
        'h1' => 'Alle Versionen an einem Ort.',
        'intro' => 'Lade den Windows-Installer herunter und sieh nach, was sich geändert hat. Die neueste Version steht zuoberst.',
        'indep' => 'Unabhängige Entwicklung',
        'support_h' => 'Meine Projekte unterstützen',
        'support_p' => 'Wenn du meine Projekte nützlich findest, kannst du ihre Weiterentwicklung finanziell unterstützen und dazu beitragen, dass diese Skripte und Tools weiterhin für alle kostenlos verfügbar bleiben. Jede Unterstützung ist freiwillig und wird sehr geschätzt.',
        'support_btn' => 'Meine Projekte unterstützen',
        'n_versions' => '%d Versionen verfügbar',
        'n_version' => '1 Version verfügbar',
        'count_note' => 'Die Zahlen sind Download-Anfragen, keine eindeutigen Nutzer oder abgeschlossenen Übertragungen.',
        'latest' => 'Neueste Version',
        'previous' => 'Frühere Version',
        'version' => 'Version',
        'requests' => 'Download-Anfragen',
        'download' => 'Setup herunterladen',
        'companion_dl' => 'Companion-Modul herunterladen',
        'log_companion' => 'Companion-Modul',
        'notes' => 'Release Notes anzeigen',
        'released' => 'veröffentlicht',
        'missing' => 'Installer fehlt auf dem Server',
        'before' => 'Vor dem Update:',
        'before_p' => 'Microsoft Teams und Teams-to-HDMIOutput-Tool schliessen und den neuen Installer ausführen. Eine Deinstallation ist nicht nötig, Einstellungen bleiben erhalten.',
        'log' => 'Download-Statistik',
        'log_total' => 'Total',
        'log_last' => 'Letzter Download',
        'log_7' => 'Letzte 7 Tage',
        'manual' => 'Handbuch',
        'none' => 'Noch keine Version veröffentlicht.',
        'requires' => 'Benötigt Windows 10/11 64 Bit, Microsoft Teams (neue App) mit freigeschalteter NDI/SDI-Richtlinie und einen zusätzlichen Monitor- oder HDMI-Ausgang.',
    ],
    'en' => [
        'subtitle' => 'Play out Teams video directly on the HDMI output of the PC, without NDI and converters.',
        'archive' => 'Download archive',
        'h1' => 'All versions in one place.',
        'intro' => 'Download the Windows installer and see what has changed. The latest available version appears first.',
        'indep' => 'Independent development',
        'support_h' => 'Support My Projects',
        'support_p' => 'If you find my projects useful, you can support their further development financially and help keep these scripts and tools freely available to everyone. Any support is voluntary and greatly appreciated.',
        'support_btn' => 'Support my Projects',
        'n_versions' => '%d versions available',
        'n_version' => '1 version available',
        'count_note' => 'Counts are download requests, not unique users or completed transfers.',
        'latest' => 'Latest version',
        'previous' => 'Previous version',
        'version' => 'Version',
        'requests' => 'Download requests',
        'download' => 'Download setup',
        'companion_dl' => 'Download Companion module',
        'log_companion' => 'Companion module',
        'notes' => 'View release notes',
        'released' => 'released',
        'missing' => 'Installer missing on the server',
        'before' => 'Before updating:',
        'before_p' => 'Close Microsoft Teams and Teams-to-HDMIOutput-Tool and run the new installer. There is no need to uninstall first; settings are kept.',
        'log' => 'Download statistics',
        'log_total' => 'Total',
        'log_last' => 'Last download',
        'log_7' => 'Last 7 days',
        'manual' => 'Manual',
        'none' => 'No version published yet.',
        'requires' => 'Requires Windows 10/11 64-bit, Microsoft Teams (new app) with the NDI/SDI policy enabled and an additional monitor or HDMI output.',
    ],
];
$t = $T[$lang];
$counts = counters();
$other = $lang === 'de' ? 'en' : 'de';
?><!DOCTYPE html>
<html lang="<?= h($lang) ?>">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Teams-to-HDMIOutput-Tool – <?= h($t['archive']) ?></title>
<link rel="icon" href="icon.png">
<style>
  :root { --bg:#0e0f12; --panel:#16181d; --panel2:#1c1f26; --line:#2a2e37; --text:#e6e7ea; --dim:#9a9ea8;
          --accent:#4f8ff0; --accent2:#7ab0ff; --ok:#5ac48a; }
  * { box-sizing: border-box; }
  body { margin:0; background:var(--bg); color:var(--text); font:16px/1.55 "Segoe UI", system-ui, -apple-system, Roboto, sans-serif; }
  a { color:var(--accent2); }
  .wrap { max-width: 980px; margin: 0 auto; padding: 32px 20px 60px; }
  header { display:flex; gap:18px; align-items:center; }
  header img { width:72px; height:72px; }
  header h2 { margin:0; font-size:28px; }
  header p { margin:2px 0 0; color:var(--dim); }
  .langs { margin-left:auto; font-size:14px; }
  .langs a { text-decoration:none; padding:4px 10px; border:1px solid var(--line); border-radius:6px; color:var(--dim); }
  .label { text-transform:uppercase; letter-spacing:.08em; font-size:12px; color:var(--accent2); font-weight:600; }
  nav { margin:26px 0 6px; }
  h1 { font-size:34px; margin:6px 0 8px; }
  .intro { color:var(--dim); max-width: 720px; }
  .card { background:var(--panel); border:1px solid var(--line); border-radius:14px; padding:22px 24px; margin:18px 0; }
  .card.latest { background:linear-gradient(180deg,#1a2233,#16181d); border-color:#2e4466; }
  .card h2 { margin:4px 0 6px; font-size:24px; }
  .meta { color:var(--dim); font-size:14px; }
  .btn { display:inline-block; background:var(--accent); color:#fff; text-decoration:none; font-weight:600;
         padding:10px 18px; border-radius:8px; margin:12px 12px 4px 0; }
  .btn.secondary { background:transparent; border:1px solid var(--line); color:var(--text); }
  .file { font-family: Consolas, monospace; font-size:13px; color:var(--dim); }
  details { margin-top:8px; }
  summary { cursor:pointer; color:var(--accent2); }
  pre.notes { white-space:pre-wrap; background:var(--panel2); border-radius:8px; padding:12px 14px; font: 14px/1.5 "Segoe UI", sans-serif; }
  .count { color:var(--dim); font-size:14px; margin-top:22px; }
  table { width:100%; border-collapse:collapse; font-size:14px; }
  th, td { text-align:left; padding:8px 10px; border-bottom:1px solid var(--line); }
  th { color:var(--dim); font-weight:600; }
  td.num { text-align:right; font-variant-numeric: tabular-nums; }
  .manual h3 { margin-top:26px; }
  .manual img { width:100%; border:1px solid var(--line); border-radius:8px; margin:8px 0 4px; }
  .manual figcaption { color:var(--dim); font-size:13px; }
  .manual ul { padding-left:20px; }
  footer { margin-top:40px; color:var(--dim); font-size:14px; display:flex; gap:18px; flex-wrap:wrap; }
</style>
</head>
<body>
<div class="wrap">
<header>
  <img src="icon.png" alt="Teams-to-HDMIOutput-Tool">
  <div><h2>Teams-to-HDMIOutput-Tool</h2><p><?= h($t['subtitle']) ?></p></div>
  <div class="langs"><a href="?lang=<?= h($other) ?>"><?= $other === 'de' ? 'Deutsch' : 'English' ?></a></div>
</header>

<nav class="label"><?= h($t['archive']) ?></nav>
<h1><?= h($t['h1']) ?></h1>
<p class="intro"><?= h($t['intro']) ?> <?= h($t['requires']) ?></p>

<section class="card">
  <div class="label"><?= h($t['indep']) ?></div>
  <h2><?= h($t['support_h']) ?></h2>
  <p><?= h($t['support_p']) ?></p>
  <a class="btn" href="?support=1"><?= h($t['support_btn']) ?></a>
</section>

<?php $n = count($releases); ?>
<p class="count"><?= h($n === 1 ? $t['n_version'] : sprintf($t['n_versions'], $n)) ?>. <?= h($t['count_note']) ?></p>

<?php if ($n === 0): ?>
  <p><?= h($t['none']) ?></p>
<?php endif; ?>

<?php $first = true; foreach ($releases as $v => $r):
    $notes = $r['notes'][$lang] ?? ($r['notes']['en'] ?? '');
    $c = (int)($counts[$v]['count'] ?? 0); ?>
<section class="card<?= $first ? ' latest' : '' ?>">
  <div class="label"><?= h($first ? $t['latest'] : $t['previous']) ?></div>
  <h2><?= h($t['version']) ?> <?= h($v) ?></h2>
  <div class="meta">Windows · 64-bit<?= $r['exists'] ? ' · ' . h(fmtSize($r['size'])) : '' ?><?= !empty($r['date']) ? ' · ' . h($t['released']) . ' ' . h($r['date']) : '' ?></div>
  <div class="meta"><?= h($t['requests']) ?>: <?= $c ?></div>
  <?php if ($r['exists']): ?>
    <a class="btn<?= $first ? '' : ' secondary' ?>" href="?download=<?= h(rawurlencode($v)) ?>"><?= h($t['download']) ?></a>
    <?php if ($r['companion'] !== ''): ?>
    <a class="btn secondary" href="?download=<?= h(rawurlencode($v)) ?>&amp;file=companion"><?= h($t['companion_dl']) ?></a>
    <?php endif; ?>
    <div class="file"><?= h($r['file']) ?><?= $r['companion'] !== '' ? ' · ' . h($r['companion']) . ' (<a href="#companion">Bitfocus Companion</a>)' : '' ?></div>
  <?php else: ?>
    <p class="meta"><?= h($t['missing']) ?></p>
  <?php endif; ?>
  <details<?= $first ? ' open' : '' ?>>
    <summary><?= h($t['notes']) ?></summary>
    <pre class="notes"><?= h($notes) ?></pre>
    <a href="?notes=<?= h(rawurlencode($v)) ?>">RELEASE_NOTES.txt</a>
  </details>
</section>
<?php $first = false; endforeach; ?>

<p><b><?= h($t['before']) ?></b> <?= h($t['before_p']) ?></p>

<?php if ($n > 0): ?>
<section class="card">
  <h2><?= h($t['log']) ?></h2>
  <table>
    <tr><th><?= h($t['version']) ?></th><th class="num"><?= h($t['log_total']) ?></th><th class="num"><?= h($t['log_7']) ?></th><th><?= h($t['log_last']) ?></th><th class="num"><?= h($t['log_companion']) ?></th></tr>
    <?php $sum = 0; $sumCompanion = 0; foreach ($releases as $v => $r):
        $e = $counts[$v] ?? ['count' => 0, 'last' => null, 'days' => []];
        $week = 0;
        foreach (($e['days'] ?? []) as $day => $k) {
            if ($day >= gmdate('Y-m-d', time() - 6 * 86400)) { $week += (int)$k; }
        }
        $sum += (int)$e['count'];
        $cm = (int)($counts["companion:$v"]['count'] ?? 0);
        $sumCompanion += $cm; ?>
      <tr><td><?= h($v) ?></td><td class="num"><?= (int)$e['count'] ?></td><td class="num"><?= $week ?></td>
          <td><?= $e['last'] ? h(gmdate('Y-m-d H:i', strtotime($e['last']))) . ' UTC' : '–' ?></td>
          <td class="num"><?= $r['companion'] !== '' || $cm > 0 ? $cm : '–' ?></td></tr>
    <?php endforeach; ?>
    <tr><th><?= h($t['log_total']) ?></th><th class="num"><?= $sum ?></th><th></th><th></th><th class="num"><?= $sumCompanion ?></th></tr>
  </table>
</section>
<?php endif; ?>

<section class="card manual" id="manual">
  <div class="label"><?= h($t['manual']) ?></div>
<?php if ($lang === 'de'): ?>
  <h2>Handbuch</h2>
  <p>Microsoft Teams kann das Video eines Teilnehmers dediziert auf Hardware-Ausgängen ausspielen, zum Beispiel auf Blackmagic-Geräten wie DeckLink-Karten oder dem UltraStudio Monitor 3G (SDI). Teams-to-HDMIOutput-Tool stellt Teams dafür ein virtuelles Ausgabegerät zur Verfügung, das sich wie eine solche Karte verhält. Das Bild erscheint randlos im Vollbild auf einem Monitor- oder HDMI-Ausgang des PCs, der Ton auf einem wählbaren Audiogerät. NDI, Konverter und zusätzliche Hardware entfallen.</p>

  <h3>1. Voraussetzungen</h3>
  <ul>
    <li>Windows 10 oder 11 (64 Bit) mit der neuen Microsoft-Teams-App.</li>
    <li>Ein zusätzlicher Bildschirmausgang (HDMI, DisplayPort, USB-C), an dem der Ziel-Monitor, Projektor, Mischer oder Recorder hängt. In den Windows-Anzeigeeinstellungen muss dieser Ausgang auf <i>Erweitern</i> stehen, nicht auf <i>Duplizieren</i>.</li>
    <li>Die Teams-Richtlinie für Broadcast-Produktion muss für dein Konto freigeschaltet sein. Die IT schaltet sie im Teams Admin Center unter <i>Besprechungen › Besprechungsrichtlinien › Audio &amp; Video › Broadcast-Produktion mit NDI- und SDI-Hardware</i> ein (PowerShell: <code>Set-CsTeamsMeetingPolicy -AllowNDIStreaming $true</code>).</li>
    <li>Blackmagic Desktop Video kann parallel installiert bleiben. Echte Blackmagic-Geräte erscheinen in Teams weiterhin, die HDMI-Ausgänge kommen zusätzlich dazu. Nach einem Update von Desktop Video zeigt das Programm einen Hinweis; ein Klick auf <i>Virtuelles Gerät reaktivieren</i> bietet die HDMI-Ausgänge wieder an.</li>
    <li><b>Nur für den optionalen Eingang <i>Active Speaker (NDI)</i>:</b> die <a href="http://ndi.link/NDIRedistV6">NDI Runtime</a> oder die kostenlosen <a href="https://ndi.video/tools/">NDI Tools</a> (enthalten die Runtime) und NDI in Teams eingeschaltet (siehe <a href="#ndi-de">Kapitel 5</a>).</li>
    <li><b>Nur für die Steuerung mit Bitfocus Companion</b> (Stream Deck usw.): <a href="https://bitfocus.io/companion">Bitfocus Companion</a> muss installiert sein, dazu das Companion-Modul des Tools (siehe <a href="#companion">unten</a>).</li>
  </ul>

  <h3>2. Installation</h3>
  <ol>
    <li>Installer ausführen, Sprache wählen und der Lizenz zustimmen. Standardmässig wird nur ein Startmenü-Eintrag angelegt, eine Desktop-Verknüpfung ist optional.</li>
    <li>Der Installer registriert das virtuelle Gerät. Danach Microsoft Teams vollständig beenden (auch im Infobereich) und neu starten.</li>
    <li>In Teams: <i>Einstellungen › App-Berechtigungen › Produktionsfunktionen</i> einschalten. Unter <i>Video-Hardware-Ausgang</i> erscheinen die Ausgänge, z. B. <i>HDMI Out 1</i>.</li>
  </ol>

  <h3>3. Ausgänge einrichten</h3>
  <ol>
    <li>Teams-to-HDMIOutput-Tool starten. Oben zeigt ein grüner Hinweis, dass das virtuelle Gerät installiert ist.</li>
    <li>Anzahl <i>HDMI-Ausgänge</i> festlegen (1 bis 8). Jeder Ausgang erscheint in Teams als eigenes Gerät – oder als mehrere, siehe <a href="#mischer">Mischer</a>.</li>
    <li>Pro Ausgang: <b>Name</b>, <b>Monitor</b> (der Bildschirm, auf dem das Bild erscheint), <b>Ton</b> (meist der HDMI-Ton desselben Monitors) und den <b>Audiopuffer</b> wählen.</li>
    <li><b>Skalierung</b>: <i>Einpassen</i> zeigt das ganze Bild mit schwarzen Balken, <i>Füllen</i> schneidet zu, <i>Strecken</i> verzerrt, <i>Auf Höhe einpassen</i> zeigt immer die ganze Bildhöhe (oben und unten wird nie abgeschnitten, schmalere Bilder bekommen seitliche Ränder). Bilder mit schwarzen Seiten im Hochformat werden nie bildfüllend gezeigt, sondern eingepasst (im Status: <i>Hochformat – eingepasst</i>).</li>
    <li><b>Ohne Signal</b>: Was der Ausgang zeigt, solange Teams nichts sendet: Schwarz, ein Testbild mit dem Namen des Ausgangs, oder der Ausgang wird ausgeblendet und der normale Desktop erscheint.</li>
    <li><i>Identifizieren</i> zeigt die Nummer des Ausgangs einige Sekunden gross auf dem Monitor.</li>
    <li><b>Formate für Teams</b>: Mit <i>50 Hz</i> bietet das Gerät nur 1080p50, 1080p25, 1080i50 und 720p50 an, mit <i>59.94/60 Hz</i> die entsprechenden 60-Hz-Formate. Die Familie wählen, die zur Bildwiederholrate des Ziel-Monitors passt, damit Bewegungen gleichmässig laufen.</li>
  </ol>
  <p>Änderungen an Anzahl, Namen und Formaten sieht Teams erst nach einem Neustart; das Programm weist darauf hin. Monitor, Ton und Skalierung wirken sofort.</p>
  <figure><img src="manual/main_de.png" alt="Hauptfenster"><figcaption>Hauptfenster mit den Ausgängen und ihrem Status.</figcaption></figure>
  <figure><img src="manual/tool_two_outputs.png" alt="Zwei HDMI-Ausgänge" style="max-width:1000px"><figcaption>Beispiel mit zwei HDMI-Ausgängen: Ausgang 1 mit drei Teams-Eingängen (umbenannt in Person A–C, Mix), Ausgang 2 mit zwei Eingängen (Schnitt, pausiert). Programm in englischer Sprache.</figcaption></figure>

  <h3>4. Im Meeting ausspielen</h3>
  <ol>
    <li>Im Meeting beim gewünschten Teilnehmer (oder der geteilten Präsentation) auf <i>…</i> (<i>Weitere Optionen</i>, engl. <i>More options</i>) klicken.</li>
    <li><i>Video an Hardware senden</i> (engl. <i>Send video to hardware</i>) wählen. Teams listet alle Ausgänge mit ihrem Namen, z. B. <i>HDMI Out 1</i> oder bei mehreren Eingängen <i>Person A</i>, <i>Person B</i>. Beim gewünschten Ausgang unter <i>Resolution</i> (Auflösung) das Format wählen und auf <i>Start</i> klicken (Bezeichnungen der englischen Teams-Oberfläche).</li>
    <li>Im Programm wechselt der Status auf <span style="color:#5ac48a">● Auf Sendung</span> mit Format, Auflösung und Bildrate. Beenden im selben Menü beim Ausgang.</li>
  </ol>
  <figure><img src="manual/teams_send_hardware.png" alt="Video an Hardware senden" style="max-width:720px"><figcaption>Teams (englisch): <i>More options › Send video to hardware</i> mit drei Teams-Eingängen eines HDMI-Ausgangs (umbenannt in Person A–C); jeweils <i>Resolution</i> und <i>Start</i>.</figcaption></figure>
  <p>Sind mehrere HDMI-Ausgänge eingerichtet, listet Teams unter <i>Send video to hardware</i> die Geräte aller Ausgänge untereinander – zuerst die Eingänge von Ausgang 1, dann die von Ausgang 2 usw. Den Eintrag des gewünschten Ausgangs bzw. Eingangs wählen.</p>
  <figure><img src="manual/teams_send_device_dropdown.png" alt="Geräteliste bei mehreren HDMI-Ausgängen" style="max-width:720px"><figcaption>Teams (englisch) mit zwei HDMI-Ausgängen: Ausgang 1 mit drei Eingängen (umbenannt in Person A–C), darunter Ausgang 2 mit <i>HDMI Out 2 · Input 1</i> und <i>Input 2</i>.</figcaption></figure>
  <p><b>Auflösung:</b> Teams sendet an Hardware-Ausgänge standardmässig in 720p. Für ein schärferes Bild in Teams unter <i>Resolution</i> 1080p wählen; angeboten werden die Formate, die unter <i>Formate für Teams</i> eingestellt sind (mit 50 Hz: 1080i50, 1080p25, 1080p50, 720p50).</p>
  <p><b>Smartphone hochkant:</b> Teams schneidet ein Video im Hochformat (z. B. ein hochkant gehaltenes Smartphone) selbst auf 16:9 zu, bevor es an einen Hardware-Ausgang geht. Beim Programm kommt nur noch der Ausschnitt aus der Mitte an; das ganze Bild lässt sich darum nicht mehr zeigen, auch nicht mit einer anderen Skalierung. Das Smartphone quer halten – dann funktioniert es einwandfrei. Nur NDI aus Teams liefert das Originalformat (siehe <a href="#ndi-de">Active Speaker (NDI)</a>).</p>
  <p>Das Programm muss laufen, damit das Bild erscheint. Mit <i>Beim Windows-Start ausführen</i> und <i>Im Infobereich weiterlaufen</i> (Einstellungen) läuft es unauffällig im Hintergrund.</p>
  <h4>Ausgabe starten und pausieren</h4>
  <p>Nach dem Programmstart sind alle Ausgaben pausiert: Teams sieht die Geräte und kann senden, auf den Monitoren erscheint aber noch nichts. Mit <i>Ausgabe starten</i> beim jeweiligen Ausgang oder <i>Alle starten</i> oben erscheint das Bild. <i>Ausgabe stoppen</i> bzw. <i>Alle pausieren</i> blendet die Ausgaben wieder aus; Teams sendet weiter, und der Ton der pausierten Ausgänge ist stumm. Beides gibt es auch im Menü des Tray-Symbols.</p>
  <p><b>Esc</b> pausiert alle Ausgaben und holt das Programm in den Vordergrund, sobald mindestens eine Ausgabe läuft – egal auf welchem Monitor. So kommst du auch bei nur einem Monitor jederzeit zurück zu Teams und zum Programm, wenn die Ausgabe (z. B. mit <i>Schwarz</i> ohne Signal) den ganzen Bildschirm füllt. Die Taste geht trotzdem auch an Teams; drückst du Esc in Teams (z. B. um das Vollbild zu verlassen), werden die Ausgaben also ebenfalls pausiert. Danach mit <i>Alle starten</i> wieder einblenden.</p>

  <h4 id="mischer">Mischer: mehrere Teams-Eingänge pro HDMI-Ausgang</h4>
  <p>Ein HDMI-Ausgang kann sich Teams gegenüber als mehrere Video-Hardware-Ausgänge ausgeben. Unter <i>Teams-Eingänge</i> die Anzahl festlegen; über alle HDMI-Ausgänge zusammen sind höchstens 10 möglich (oben steht, wie viele belegt sind). In Teams heissen sie dann z. B. <i>HDMI Out 1 · Input 1</i>, <i>HDMI Out 1 · Input 2</i> usw.; mit <i>Namen...</i> lassen sie sich umbenennen. Nach einer Änderung Teams neu starten.</p>
  <ol>
    <li>Im Meeting jedem Teams-Eingang einen Teilnehmer zuweisen (<i>Video an Hardware senden</i>) und die Auflösung wählen – das bleibt Handarbeit in Teams.</li>
    <li>Im Programm zeigen die Knöpfe unter <i>Programm</i> alle Eingänge des Ausgangs: <b>rot</b> ist der Eingang, der auf dem Monitor zu sehen ist, die Linie unten wird <b>grün</b>, sobald Teams auf diesen Eingang ein Bild sendet (orange: Teams verbunden, noch kein Bild). Ein Klick schaltet um.</li>
    <li><b>Übergang</b>: <i>Schnitt</i> wechselt sofort, <i>Mix</i> blendet das Bild während der eingestellten Zeit über (auf der Grafikkarte).</li>
  </ol>
  <p>Teams sendet auf alle Eingänge weiter, das Umschalten ist darum ohne Verzögerung möglich. Die Signalanzeige ist nur bei gestarteter Ausgabe aktiv.</p>
  <figure><img src="manual/tool_mixer_3inputs.png" alt="Mischer mit drei Eingängen" style="max-width:1000px"><figcaption>Ein HDMI-Ausgang mit drei Teams-Eingängen: <i>2 Person B</i> ist auf Sendung (rot), Übergang <i>Mix</i> 500 ms. Programm in englischer Sprache.</figcaption></figure>
  <p><b>Ton:</b> Teams schickt auf jeden Hardware-Ausgang denselben Meeting-Ton (die ganze Mischung, nicht den Ton des gezeigten Teilnehmers) – auch mit der Teams-Einstellung für isolierten Ton pro Stream, die nur für NDI gilt. Darum spielt jeder HDMI-Ausgang den Ton von <i>einem</i> Eingang, und der Ton bleibt beim Umschalten und Überblenden des Bildes unverändert. Unter <b>Ton von</b> wählst du <i>Automatisch</i> (der erste Eingang mit Ton) oder einen bestimmten Eingang. Liefert dieser Eingang keinen Ton mehr (z. B. weil Teams nicht mehr auf ihn sendet), übernimmt nach einer halben Sekunde der nächste Eingang mit Ton, kurz aus- und eingeblendet; der gewählte Eingang bekommt den Ton zurück, sobald er wieder 2 Sekunden liefert. Im Status steht <i>Ton: Input 2</i>, bei einer Ersatzquelle mit <i>(Ersatz)</i>. Gespielt werden die Kanäle 1 und 2 als Stereo. Einen «Active Speaker» anhand des Tons gibt es über Hardware-Ausgänge deshalb nicht – dafür lässt sich der Active Speaker von Teams über NDI als Eingang hinzufügen (siehe <a href="#ndi-de">Kapitel 5</a>).</p>
  <p><b>Presets</b> (unten im Fenster) speichern, welchen Eingang jeder Ausgang zeigt, und rufen diese Belegung mit einem Klick wieder ab.</p>

  <h4>Fernsteuerung (REST API) und Bitfocus Companion</h4>
  <p>Das Programm lässt sich über HTTP fernsteuern (Einstellungen › <i>Fernsteuerung</i>, standardmässig ein, Port 8765, nur von diesem Computer). Für Zugriff von einem anderen Computer <i>Zugriff von anderen Computern im Netzwerk erlauben</i> einschalten und am besten einen <i>API-Token</i> setzen. Befehle (Ausgänge, Eingänge und Presets ab 1 gezählt):</p>
  <ul>
    <li><code>GET /api/state</code> – Zustand aller Ausgänge mit Programm, Eingängen und Signal</li>
    <li><code>GET /api/outputs/1/program/2</code> – Ausgang 1 zeigt Teams-Eingang 2 (auch <code>POST /api/outputs/1/program</code> mit <code>{"input": 2}</code>)</li>
    <li><code>POST /api/outputs/1/start</code>, <code>/pause</code>, <code>/api/start-all</code>, <code>/api/pause-all</code></li>
    <li><code>POST /api/outputs/1/audio</code> mit <code>{"source": "auto"}</code> oder <code>{"source": 2}</code> – Ton von (auch <code>/audio/auto</code>, <code>/audio/2</code>)</li>
    <li><code>POST /api/outputs/1/activespeaker</code> mit <code>{"enabled": true, "source": "", "delayMs": 80}</code> – Eingang <i>Active Speaker (NDI)</i> ein/aus (leere Quelle = automatisch); <code>GET /api/outputs/1/program/activespeaker</code> zeigt ihn; <code>GET /api/ndi/sources</code> – NDI-Quellen im Netzwerk</li>
    <li><code>POST /api/outputs/1/snapshot</code> – aktuelles Bild als PNG + JSON in den Log-Ordner (Diagnose)</li>
    <li><code>POST /api/outputs/1/transition</code> mit <code>{"type": "mix", "durationMs": 500}</code> oder <code>{"type": "cut"}</code></li>
    <li><code>GET /api/presets</code>, <code>POST /api/presets</code> mit <code>{"name": "..."}</code>, <code>POST /api/presets/3/recall</code>, <code>DELETE /api/presets/3</code></li>
  </ul>
  <p>Mit Token den Header <code>X-Api-Token</code> mitsenden oder <code>?token=...</code> an die URL hängen. Für <b>Bitfocus Companion</b> gibt es ein eigenes Modul (<i>Teams HDMI Out</i>) mit Aktionen, Rückmeldungen (rot = Programm, grün = Signal), Variablen und fertigen Tasten. Ohne Modul funktioniert auch <i>Generic HTTP</i> mit den GET-Adressen oben. Installation: siehe <a href="#companion">Bitfocus Companion</a> unten.</p>

  <h4>Ressourcen</h4>
  <p>Unten im Fenster steht, was das Programm braucht und wie stark der Computer ausgelastet ist: <b>Tool</b> (Prozessor, Arbeitsspeicher, <i>geteilt</i> = Speicher für die Bilder der Teams-Eingänge, Grafikkarte und Grafikspeicher), <b>Teams</b> (die Teams-Prozesse, in denen das virtuelle Gerät läuft) und <b>Computer</b> (gesamte Last). Grün ist unkritisch, orange erhöht, rot hoch. Gemessen wird nur, solange das Fenster offen ist; im Infobereich zeigt der Tooltip des Symbols Prozessor und Arbeitsspeicher. Grafikkarten-Werte stammen aus denselben Windows-Zählern wie im Task-Manager; fehlen sie, zeigt das Programm seine eigene Messung der Grafikkarten-Zeit.</p>
  <p>Sparsam gebaut: Nur der gezeigte Eingang (und während eines Mix der vorherige) wird zur Grafikkarte übertragen, die übrigen Eingänge werden nur beobachtet. Speicher für Bilder und Ton wird erst belegt, wenn Teams tatsächlich sendet, und nur so gross wie das Format verlangt – ein unbenutzter Eingang braucht 64 KB statt rund 30 MB. Ein Bild wird genau einmal gezeichnet, wenn es neu ist; die Grafikkarte hält es bis zum nächsten.</p>

  <h3 id="ndi-de">5. Active Speaker (NDI)</h3>
  <p>Teams bietet den <i>Active Speaker</i> (wer gerade spricht) nicht als Hardware-Ausgang an, nur über <b>NDI</b>. Das Tool kann ihn deshalb pro HDMI-Ausgang als zusätzlichen Eingang <i>Active Speaker (NDI)</i> empfangen und wie die Teams-Eingänge schalten und überblenden. Mehr NDI gibt es bewusst nicht: Wer sonst mit NDI arbeitet, braucht die Hardware-Ausgabe nicht.</p>
  <ol>
    <li><b>NDI Runtime installieren:</b> die <a href="http://ndi.link/NDIRedistV6">NDI Runtime</a> oder die kostenlosen <a href="https://ndi.video/tools/">NDI Tools</a> (enthalten die Runtime). Ohne sie zeigt der Ausgang <i>NDI Runtime nicht installiert</i> mit beiden Links; alles andere läuft normal.</li>
    <li><b>NDI in Teams einschalten:</b> Der Administrator muss NDI in der Besprechungsrichtlinie erlauben (siehe Voraussetzungen). Dann in Teams NDI einschalten und im Meeting das Senden über NDI starten.</li>
    <?php if (is_file(__DIR__ . '/manual/ndi_teams_de.png')): ?><figure><img src="manual/ndi_teams_de.png" alt="NDI in den Teams-Einstellungen" style="max-width:720px"><figcaption>NDI in den Teams-Einstellungen einschalten.</figcaption></figure><?php endif; ?>
    <?php if (is_file(__DIR__ . '/manual/ndi_meeting_de.png')): ?><figure><img src="manual/ndi_meeting_de.png" alt="NDI im Meeting" style="max-width:720px"><figcaption>Im Meeting das Senden über NDI starten.</figcaption></figure><?php endif; ?>
    <li><b>Im Tool:</b> beim Ausgang unter <i>Active Speaker (NDI)</i> <i>Als Eingang hinzufügen</i> ankreuzen. <i>Automatisch</i> nimmt den Active Speaker von Teams auf diesem Computer; bieten mehrere Computer einen an, lässt er sich in der Liste wählen (Active-Speaker-Quellen zuerst, andere NDI-Quellen darunter). <i>Suchen</i> durchsucht das Netzwerk erneut.</li>
    <?php if (is_file(__DIR__ . '/manual/ndi_dialog_de.png')): ?><figure><img src="manual/ndi_dialog_de.png" alt="Active Speaker im Tool" style="max-width:720px"><figcaption>Active Speaker (NDI) als Eingang eines Ausgangs.</figcaption></figure><?php endif; ?>
    <li><b>Schalten:</b> Der Eingang erscheint als weiterer Knopf unter <i>Programm</i> (z. B. <i>4 Active Speaker (NDI)</i>), auch in Presets, in der REST API und in Companion. Er zählt nicht zu den 10 Teams-Eingängen.</li>
  </ol>
  <ul>
    <li><b>Ressourcen:</b> Empfangen wird nur, solange der Active Speaker gezeigt, überblendet oder als Ton verwendet wird, und 10 Sekunden danach. Beim ersten Umschalten dauert das Verbinden darum einen Moment.</li>
    <li><b>Verzögerung:</b> NDI kommt meist mit einer etwas anderen Verzögerung an als die Hardware-Ausgänge. Das Bild lässt sich um 0–500 ms verzögern, damit Schnitte zu den Teams-Eingängen passen.</li>
    <li><b>Hochkant:</b> Über NDI kommt das Bild im Originalformat, ein hochkant gehaltenes Smartphone also ganz, mit schwarzen Rändern links und rechts.</li>
    <li><b>Ton:</b> Unter <i>Ton von</i> kann auch der Active Speaker gewählt werden; das Tool spielt NDI-Ton mit 48 kHz (Kanäle 1 und 2).</li>
    <li>Bilder bis 1920×1080. Beim ersten Suchen nach NDI-Quellen kann Windows einmal fragen, ob das Programm das Netzwerk benutzen darf. NDI&reg; ist eine eingetragene Marke von Vizrt NDI AB.</li>
  </ul>
<h3>6. Einstellungen</h3>
  <p>Sprache (Deutsch/Englisch), <i>Beim Windows-Start ausführen</i> (Standard aus), <i>Beim Schliessen im Infobereich weiterlaufen</i> (Standard aus) und das Diagnose-Log des virtuellen Geräts. Unter <i>Updates</i> lässt sich die Prüfung beim Programmstart ein- oder ausschalten, sofort nach einem Update suchen und dieses Versionsarchiv öffnen.</p>
  <p><b>Verarbeitung</b>: Das Bild wird auf der Grafikkarte für den Monitor umgewandelt; das braucht am wenigsten Rechenzeit. Mit <i>Automatisch (empfohlen)</i> misst das Programm laufend Grafikkarten-Zeit, Prozessorlast und verpasste Bilder. Ist die Grafikkarte deutlich überlastet und der Prozessor frei, übernimmt der Prozessor die Umwandlung, und umgekehrt (frühestens alle 10 Sekunden). Werden unter hoher Last Bilder verpasst, erhöht das Programm die Priorität seiner Ausgaben und senkt sie nach 30 Sekunden ohne Aussetzer wieder. <i>GPU bevorzugen</i> und <i>CPU bevorzugen</i> legen die Umwandlung fest. Im Status jedes Ausgangs steht, wo gerade umgewandelt wird (GPU oder CPU).</p>
  <figure><img src="manual/settings_de.png" alt="Einstellungen" style="max-width:620px"><figcaption>Einstellungen.</figcaption></figure>

  <h3>7. Updates</h3>
  <p>Ist eine neue Version verfügbar, meldet sich das Programm mit den Release Notes und lädt das Update auf Wunsch direkt herunter. Ist keine neue Version da, erscheint beim Start keine Meldung.</p>

  <h3>8. Fehlersuche</h3>
  <ul>
    <li><b>Teams zeigt keine Ausgänge:</b> Richtlinie und <i>Produktionsfunktionen</i> prüfen, Teams vollständig neu starten. Im Programm muss oben <i>Virtuelles Gerät installiert</i> stehen.</li>
    <li><b>Kein Bild:</b> Ist beim Ausgang der richtige Monitor gewählt und steht Windows auf <i>Erweitern</i>? <i>Identifizieren</i> hilft bei der Zuordnung.</li>
    <li><b>Diagnose-Log:</b> <i>Datei › Log-Ordner öffnen</i>. Dort protokolliert das virtuelle Gerät, wie Teams es verwendet: pro Ausgang Bildmodus, Pixelformat, Tonformat und einmal pro Sekunde den Tonpegel jedes Kanals. Bei Problemen bitte dieses Log mitschicken.</li>
    <li><b>Bild falsch skaliert (z. B. Hochformat):</b> <i>Datei › Aktuelle Bilder speichern (Diagnose)</i> legt das Bild, das Teams gerade auf jeden Ausgang sendet, unverändert als PNG in den Log-Ordner, dazu eine JSON-Datei mit Format und erkanntem Bildbereich (auch per REST: <code>POST /api/outputs/1/snapshot</code>). Daran sieht man, was Teams tatsächlich schickt. Erkennungen protokolliert <code>outputs.log</code> im selben Ordner.</li>
  </ul>
<?php else: ?>
  <h2>Manual</h2>
  <p>Microsoft Teams can play out the video of a participant on dedicated hardware outputs, for example on Blackmagic devices such as DeckLink cards or the UltraStudio Monitor 3G (SDI). Teams-to-HDMIOutput-Tool offers Teams a virtual output device that behaves like such a card. The picture appears borderless and full screen on a monitor or HDMI output of the PC, the sound on a selectable audio device. No NDI, no converters, no extra hardware.</p>

  <h3>1. Requirements</h3>
  <ul>
    <li>Windows 10 or 11 (64-bit) with the new Microsoft Teams app.</li>
    <li>An additional display output (HDMI, DisplayPort, USB-C) connected to the target monitor, projector, switcher or recorder. In the Windows display settings this output must be set to <i>Extend</i>, not <i>Duplicate</i>.</li>
    <li>The Teams policy for broadcast production must be enabled for your account. IT enables it in the Teams admin center under <i>Meetings › Meeting policies › Audio &amp; video › Broadcast production with NDI and SDI hardware</i> (PowerShell: <code>Set-CsTeamsMeetingPolicy -AllowNDIStreaming $true</code>).</li>
    <li>Blackmagic Desktop Video can stay installed. Real Blackmagic devices still appear in Teams, the HDMI outputs are added to them. After a Desktop Video update the program shows a notice; click <i>Re-activate virtual device</i> to offer the HDMI outputs again.</li>
    <li><b>Only for the optional input <i>Active Speaker (NDI)</i>:</b> the <a href="http://ndi.link/NDIRedistV6">NDI Runtime</a> or the free <a href="https://ndi.video/tools/">NDI Tools</a> (they include the runtime) and NDI turned on in Teams (see <a href="#ndi-en">chapter 5</a>).</li>
    <li><b>Only for control with Bitfocus Companion</b> (Stream Deck etc.): <a href="https://bitfocus.io/companion">Bitfocus Companion</a> must be installed, plus the tool's Companion module (see <a href="#companion">below</a>).</li>
  </ul>

  <h3>2. Installation</h3>
  <ol>
    <li>Run the installer, choose the language and accept the licence. By default only a Start menu entry is created, a desktop shortcut is optional.</li>
    <li>The installer registers the virtual device. Then quit Microsoft Teams completely (also in the notification area) and start it again.</li>
    <li>In Teams: switch on <i>Settings › App permissions › Production capabilities</i>. The outputs appear under <i>Video hardware out</i>, e.g. <i>HDMI Out 1</i>.</li>
  </ol>

  <h3>3. Setting up the outputs</h3>
  <ol>
    <li>Start Teams-to-HDMIOutput-Tool. A green note at the top shows that the virtual device is installed.</li>
    <li>Set the number of <i>HDMI outputs</i> (1 to 8). Every output appears in Teams as a device of its own – or as several, see <a href="#mixer">Mixer</a>.</li>
    <li>For each output choose the <b>name</b>, the <b>monitor</b> (the screen that shows the picture), the <b>audio</b> output (usually the HDMI audio of the same monitor) and the <b>audio buffer</b>.</li>
    <li><b>Scaling</b>: <i>Fit</i> shows the whole picture with black bars, <i>Fill</i> crops, <i>Stretch</i> distorts, <i>Fit to height</i> always shows the full height of the picture (never cropped at the top or bottom, narrower pictures get side bars). Portrait pictures with black sides are never shown full screen but fitted (status: <i>Portrait – fitted</i>).</li>
    <li><b>Without signal</b>: what the output shows while Teams sends nothing: black, a test pattern with the name of the output, or the output is hidden and the normal desktop appears.</li>
    <li><i>Identify</i> shows the number of the output large on the monitor for a few seconds.</li>
    <li><b>Formats offered to Teams</b>: with <i>50 Hz</i> the device offers only 1080p50, 1080p25, 1080i50 and 720p50, with <i>59.94/60 Hz</i> the corresponding 60 Hz formats. Choose the family that matches the refresh rate of the target monitor for smooth motion.</li>
  </ol>
  <p>Teams sees changes to the number, names and formats only after a restart; the program points this out. Monitor, audio and scaling take effect immediately.</p>
  <figure><img src="manual/main_en.png" alt="Main window"><figcaption>Main window with the outputs and their status.</figcaption></figure>
  <figure><img src="manual/tool_two_outputs.png" alt="Two HDMI outputs" style="max-width:1000px"><figcaption>Example with two HDMI outputs: output 1 with three Teams inputs (renamed Person A–C, mix), output 2 with two inputs (cut, paused).</figcaption></figure>

  <h3>4. Playing out in a meeting</h3>
  <ol>
    <li>In the meeting click <i>…</i> (<i>More options</i>) at the participant (or the shared presentation).</li>
    <li>Choose <i>Send video to hardware</i>. Teams lists all outputs by name, e.g. <i>HDMI Out 1</i>, or with several inputs <i>Person A</i>, <i>Person B</i>. At the output you want, choose the format under <i>Resolution</i> and click <i>Start</i>.</li>
    <li>In the program the status changes to <span style="color:#5ac48a">● On air</span> with format, resolution and frame rate. Stop in the same menu at the output.</li>
  </ol>
  <figure><img src="manual/teams_send_hardware.png" alt="Send video to hardware" style="max-width:720px"><figcaption>Teams: <i>More options › Send video to hardware</i> with the three Teams inputs of one HDMI output (renamed Person A–C); each with <i>Resolution</i> and <i>Start</i>.</figcaption></figure>
  <p>With several HDMI outputs set up, Teams lists the devices of all outputs below each other under <i>Send video to hardware</i> – first the inputs of output 1, then those of output 2 and so on. Choose the entry of the output or input you want.</p>
  <figure><img src="manual/teams_send_device_dropdown.png" alt="Device list with several HDMI outputs" style="max-width:720px"><figcaption>Teams with two HDMI outputs: output 1 with three inputs (renamed Person A–C), below it output 2 with <i>HDMI Out 2 · Input 1</i> and <i>Input 2</i>.</figcaption></figure>
  <p><b>Resolution:</b> Teams sends to hardware outputs in 720p by default. For a sharper picture choose 1080p under <i>Resolution</i>; Teams offers the formats set under <i>Formats offered to Teams</i> (with 50 Hz: 1080i50, 1080p25, 1080p50, 720p50).</p>
  <p><b>Smartphone held upright:</b> Teams itself crops a portrait video (e.g. a smartphone held upright) to 16:9 before it goes to a hardware output. The program only receives the centre part, so the whole picture cannot be shown any more, not with another scaling either. Hold the smartphone horizontally – then it works perfectly. Only NDI from Teams delivers the original aspect ratio.</p>
  <p>The program must be running for the picture to appear. With <i>Run on startup</i> and <i>Keep running in the system tray</i> (settings) it runs unobtrusively in the background.</p>
  <h4>Starting and pausing the outputs</h4>
  <p>After the program starts, all outputs are paused: Teams sees the devices and can send, but nothing appears on the monitors yet. <i>Start output</i> on an output or <i>Start all</i> at the top shows the picture. <i>Stop output</i> or <i>Pause all</i> hides the outputs again; Teams keeps sending and the sound of paused outputs is muted. Both are also in the menu of the tray icon.</p>
  <p><b>Esc</b> pauses all outputs and brings the program to the front whenever at least one output is running – on whatever monitor. So even with only one monitor you can always get back to Teams and the program when the output (e.g. <i>Black</i> without signal) fills the whole screen. The key still reaches Teams as well; pressing Esc in Teams (e.g. to leave full screen) therefore also pauses the outputs. Show them again with <i>Start all</i>.</p>

  <h4 id="mixer">Mixer: several Teams inputs per HDMI output</h4>
  <p>An HDMI output can present itself to Teams as several video hardware outputs. Set their number under <i>Teams inputs</i>; over all HDMI outputs together at most 10 are possible (the top of the window shows how many are used). In Teams they are called e.g. <i>HDMI Out 1 · Input 1</i>, <i>HDMI Out 1 · Input 2</i> and so on; <i>Names...</i> renames them. Restart Teams after a change.</p>
  <ol>
    <li>In the meeting assign a participant to each Teams input (<i>Send video to hardware</i>) and choose the resolution – this stays manual work in Teams.</li>
    <li>In the program the buttons under <i>Program</i> show all inputs of the output: <b>red</b> is the input shown on the monitor, the line at the bottom turns <b>green</b> as soon as Teams sends a picture to this input (orange: Teams connected, no picture yet). A click switches.</li>
    <li><b>Transition</b>: <i>Cut</i> switches at once, <i>Mix</i> crossfades the picture over the set time (on the graphics card).</li>
  </ol>
  <p>Teams keeps sending to all inputs, so switching has no delay. The signal display is only active while the output is started.</p>
  <figure><img src="manual/tool_mixer_3inputs.png" alt="Mixer with three inputs" style="max-width:1000px"><figcaption>One HDMI output with three Teams inputs: <i>2 Person B</i> is on air (red), transition <i>Mix</i> 500 ms.</figcaption></figure>
  <p><b>Sound:</b> Teams sends the same meeting sound to every hardware output (the whole mix, not the sound of the participant shown) – also with the Teams setting for isolated audio per stream, which only applies to NDI. Therefore each HDMI output plays the sound of <i>one</i> input, and the sound stays unchanged when the picture is switched or crossfaded. Under <b>Sound from</b> choose <i>Automatic</i> (the first input with sound) or a particular input. If that input stops delivering sound (e.g. because Teams no longer sends to it), the next input with sound takes over after half a second, with a short fade out and in; the chosen input gets the sound back once it has delivered again for 2 seconds. The status shows <i>Sound: Input 2</i>, with <i>(fallback)</i> for a fallback source. Channels 1 and 2 are played as stereo. An &quot;active speaker&quot; based on the sound is therefore not possible through hardware outputs – instead the Teams active speaker can be added as an input over NDI (see <a href="#ndi-en">chapter 5</a>).</p>
  <p><b>Presets</b> (at the bottom of the window) store which input every output shows and recall this routing with one click.</p>

  <h4>Remote control (REST API) and Bitfocus Companion</h4>
  <p>The program can be remote controlled over HTTP (Settings › <i>Remote control</i>, on by default, port 8765, only from this computer). For access from another computer switch on <i>Allow access from other computers in the network</i> and preferably set an <i>API token</i>. Commands (outputs, inputs and presets counted from 1):</p>
  <ul>
    <li><code>GET /api/state</code> – state of all outputs with program, inputs and signal</li>
    <li><code>GET /api/outputs/1/program/2</code> – output 1 shows Teams input 2 (also <code>POST /api/outputs/1/program</code> with <code>{"input": 2}</code>)</li>
    <li><code>POST /api/outputs/1/start</code>, <code>/pause</code>, <code>/api/start-all</code>, <code>/api/pause-all</code></li>
    <li><code>POST /api/outputs/1/audio</code> with <code>{"source": "auto"}</code> or <code>{"source": 2}</code> – sound from (also <code>/audio/auto</code>, <code>/audio/2</code>)</li>
    <li><code>POST /api/outputs/1/activespeaker</code> with <code>{"enabled": true, "source": "", "delayMs": 80}</code> – input <i>Active Speaker (NDI)</i> on/off (empty source = automatic); <code>GET /api/outputs/1/program/activespeaker</code> shows it; <code>GET /api/ndi/sources</code> – NDI sources in the network</li>
    <li><code>POST /api/outputs/1/snapshot</code> – current picture as PNG + JSON in the log folder (diagnostics)</li>
    <li><code>POST /api/outputs/1/transition</code> with <code>{"type": "mix", "durationMs": 500}</code> or <code>{"type": "cut"}</code></li>
    <li><code>GET /api/presets</code>, <code>POST /api/presets</code> with <code>{"name": "..."}</code>, <code>POST /api/presets/3/recall</code>, <code>DELETE /api/presets/3</code></li>
  </ul>
  <p>With a token send the header <code>X-Api-Token</code> or append <code>?token=...</code> to the URL. For <b>Bitfocus Companion</b> there is a module of its own (<i>Teams HDMI Out</i>) with actions, feedbacks (red = program, green = signal), variables and ready-made buttons. Without the module, <i>Generic HTTP</i> works with the GET addresses above. Installation: see <a href="#companion">Bitfocus Companion</a> below.</p>

  <h4>Resources</h4>
  <p>The bottom of the window shows what the program uses and how busy the computer is: <b>Tool</b> (processor, memory, <i>shared</i> = memory for the pictures of the Teams inputs, graphics card and video memory), <b>Teams</b> (the Teams processes the virtual device runs in) and <b>Computer</b> (total load). Green is fine, orange raised, red high. It is only measured while the window is open; in the notification area the tooltip of the icon shows processor and memory. Graphics card values come from the same Windows counters as the Task Manager; without them the program shows its own measurement of the graphics card time.</p>
  <p>Built to be frugal: only the input on screen (and the previous one during a mix) is sent to the graphics card, the other inputs are only watched. Memory for pictures and sound is only taken when Teams really sends, and only as large as the format needs – an unused input needs 64 KB instead of about 30 MB. A picture is drawn exactly once when it is new; the graphics card keeps it until the next one.</p>

  <h3 id="ndi-en">5. Active Speaker (NDI)</h3>
  <p>Teams does not offer the <i>active speaker</i> (whoever is talking) as a hardware output, only over <b>NDI</b>. The tool can therefore receive it as an additional input <i>Active Speaker (NDI)</i> per HDMI output and switch and crossfade it like the Teams inputs. There is deliberately no more NDI than that: whoever otherwise works with NDI does not need the hardware output.</p>
  <ol>
    <li><b>Install the NDI Runtime:</b> the <a href="http://ndi.link/NDIRedistV6">NDI Runtime</a> or the free <a href="https://ndi.video/tools/">NDI Tools</a> (they include the runtime). Without it the output shows <i>NDI Runtime not installed</i> with both links; everything else keeps working.</li>
    <li><b>Turn on NDI in Teams:</b> the administrator must allow NDI in the meeting policy (see requirements). Then turn on NDI in Teams and start sending over NDI in the meeting.</li>
    <?php if (is_file(__DIR__ . '/manual/ndi_teams_en.png')): ?><figure><img src="manual/ndi_teams_en.png" alt="NDI in the Teams settings" style="max-width:720px"><figcaption>Turning on NDI in the Teams settings.</figcaption></figure><?php endif; ?>
    <?php if (is_file(__DIR__ . '/manual/ndi_meeting_en.png')): ?><figure><img src="manual/ndi_meeting_en.png" alt="NDI in the meeting" style="max-width:720px"><figcaption>Starting to send over NDI in the meeting.</figcaption></figure><?php endif; ?>
    <li><b>In the tool:</b> at the output, tick <i>Add as input</i> under <i>Active Speaker (NDI)</i>. <i>Automatic</i> takes the Teams active speaker of this computer; if several computers offer one, it can be chosen in the list (active speaker sources first, other NDI sources below). <i>Search</i> searches the network again.</li>
    <?php if (is_file(__DIR__ . '/manual/ndi_dialog_en.png')): ?><figure><img src="manual/ndi_dialog_en.png" alt="Active speaker in the tool" style="max-width:720px"><figcaption>Active Speaker (NDI) as input of an output.</figcaption></figure><?php endif; ?>
    <li><b>Switching:</b> the input appears as a further button under <i>Program</i> (e.g. <i>4 Active Speaker (NDI)</i>), also in presets, in the REST API and in Companion. It does not count toward the 10 Teams inputs.</li>
  </ol>
  <ul>
    <li><b>Resources:</b> it is only received while the active speaker is shown, crossfaded or used for the sound, and for 10 seconds after that. The first switch to it therefore takes a moment to connect.</li>
    <li><b>Delay:</b> NDI usually arrives with a slightly different delay than the hardware outputs. The picture can be delayed by 0–500 ms so that cuts to the Teams inputs match.</li>
    <li><b>Portrait:</b> over NDI the picture keeps its original format, so a smartphone held upright is shown in full, with black sides left and right.</li>
    <li><b>Sound:</b> <i>Sound from</i> can also be the active speaker; the tool plays NDI sound at 48 kHz (channels 1 and 2).</li>
    <li>Pictures up to 1920×1080. When searching for NDI sources for the first time, Windows may ask once whether the program may use the network. NDI&reg; is a registered trademark of Vizrt NDI AB.</li>
  </ul>
<h3>6. Settings</h3>
  <p>Language (German/English), <i>Run on startup</i> (default off), <i>Keep running in the system tray when closing</i> (default off) and the diagnostic log of the virtual device. Under <i>Updates</i> the check at program start can be switched on or off, an update check started immediately and this archive opened.</p>
  <p><b>Processing</b>: the picture is converted for the monitor on the graphics card, which needs the least processing time. With <i>Automatic (recommended)</i> the program keeps measuring graphics card time, processor load and missed frames. If the graphics card is clearly overloaded and the processor has room, the processor takes over the conversion, and the other way round (at most every 10 seconds). If frames are missed under high load, the program raises the priority of its outputs and lowers it again after 30 seconds without dropouts. <i>Prefer GPU</i> and <i>Prefer CPU</i> fix the conversion. The status of each output shows where it is converted (GPU or CPU).</p>
  <figure><img src="manual/settings_en.png" alt="Settings" style="max-width:620px"><figcaption>Settings.</figcaption></figure>

  <h3>7. Updates</h3>
  <p>When a new version is available, the program shows the release notes and can download the update directly. If there is no new version, nothing is shown at start.</p>

  <h3>8. Troubleshooting</h3>
  <ul>
    <li><b>Teams shows no outputs:</b> check the policy and <i>Production capabilities</i>, restart Teams completely. The program must show <i>Virtual device installed</i> at the top.</li>
    <li><b>No picture:</b> is the right monitor chosen for the output and is Windows set to <i>Extend</i>? <i>Identify</i> helps to tell the outputs apart.</li>
    <li><b>Diagnostic log:</b> <i>File › Open log folder</i>. The virtual device records there how Teams uses it: per output the display mode, pixel format, audio format and, once per second, the audio level of each channel. Please include this log when reporting a problem.</li>
    <li><b>Picture scaled wrongly (e.g. portrait):</b> <i>File › Save current pictures (diagnostics)</i> saves the picture Teams is sending to each output unchanged as PNG in the log folder, with a JSON file holding the format and the detected picture area (also via REST: <code>POST /api/outputs/1/snapshot</code>). It shows what Teams really sends. Detections are recorded in <code>outputs.log</code> in the same folder.</li>
  </ul>
<?php endif; ?>
</section>

<?php
// newest Companion module of all releases, for the how-to below
$companionVersion = '';
foreach ($releases as $v => $r) {
    if ($r['companion'] !== '') { $companionVersion = (string)$v; break; }
}
$companionLink = $companionVersion !== '' ? '?download=' . rawurlencode($companionVersion) . '&file=companion' : '';
?>
<section class="card manual" id="companion">
  <div class="label">How-to</div>
  <h2>Bitfocus Companion</h2>
<?php if ($lang === 'de'): ?>
  <p>Mit dem Companion-Modul schaltest du per Stream Deck oder Companion-Oberfläche zwischen den Teams-Eingängen der HDMI-Ausgänge um, startest und pausierst Ausgaben und rufst Presets ab. Die Tasten zeigen rot den Eingang, der gerade zu sehen ist, und grün, wenn Teams auf einen Eingang ein Bild sendet.</p>
  <ol>
    <li>Das Modul herunterladen<?php if ($companionLink !== ''): ?>: <a href="<?= h($companionLink) ?>"><?= h($releases[$companionVersion]['companion']) ?></a><?php else: ?> (Datei <code>habster-teams-hdmi-output-….tgz</code> bei der jeweiligen Version oben)<?php endif; ?>.</li>
    <li>In Companion <i>Modules › Import module package</i> öffnen und die heruntergeladene <code>.tgz</code>-Datei wählen.</li>
    <li>Unter <i>Connections</i> eine Verbindung hinzufügen: nach <i>Teams HDMI</i> suchen und <i>Teams HDMI Out</i> (Teams-to-HDMIOutput-Tool) wählen.</li>
    <li>Verbindung einstellen: <b>Host</b> <code>127.0.0.1</code>, wenn Companion auf demselben PC läuft, sonst die IP-Adresse des PCs mit dem Tool; <b>Port</b> <code>8765</code>; <b>API-Token</b> nur, wenn im Tool einer gesetzt ist.</li>
    <li>Im Tool unter <i>Einstellungen › Fernsteuerung (REST API)</i> muss die Fernsteuerung eingeschaltet sein (Standard). Läuft Companion auf einem anderen Computer, zusätzlich <i>Zugriff von anderen Computern im Netzwerk erlauben</i> einschalten (Windows fragt eventuell nach einer Firewall-Freigabe) und am besten einen Token setzen.</li>
    <li>Unter <i>Presets</i> der Verbindung liegen fertige Tasten: pro Ausgang je eine Taste für jeden Teams-Eingang (rot = Programm, grün = Signal), Start/Pause, Schnitt/Mix, <i>Alle starten</i>, <i>Alle pausieren</i> und die gespeicherten Presets. Einfach auf die Tasten ziehen.</li>
  </ol>
  <p><b>Ohne Modul:</b> Companions Modul <i>Generic HTTP</i> funktioniert ebenfalls, mit GET-Anfragen wie <code>http://&lt;host&gt;:8765/api/outputs/1/program/2?token=…</code> (Ausgang 1 zeigt Teams-Eingang 2; <code>?token=…</code> nur mit Token). Weitere Befehle stehen im Handbuch unter <i>Fernsteuerung</i>. Rückmeldungen (rot/grün) gibt es nur mit dem Modul.</p>
  <p class="meta">Das Modul ist für die Companion-Modulschnittstelle 1.11 gebaut (Laufzeit Node 22) und braucht eine Companion-Version, die Module importieren kann. Lehnt Companion das Modul ab, bitte die Companion-Version melden.</p>
<?php else: ?>
  <p>With the Companion module you switch between the Teams inputs of the HDMI outputs from a Stream Deck or the Companion interface, start and pause outputs and recall presets. The buttons light up red for the input that is shown and green when Teams sends a picture to an input.</p>
  <ol>
    <li>Download the module<?php if ($companionLink !== ''): ?>: <a href="<?= h($companionLink) ?>"><?= h($releases[$companionVersion]['companion']) ?></a><?php else: ?> (file <code>habster-teams-hdmi-output-….tgz</code> at the version above)<?php endif; ?>.</li>
    <li>In Companion open <i>Modules › Import module package</i> and choose the downloaded <code>.tgz</code> file.</li>
    <li>Under <i>Connections</i> add a connection: search for <i>Teams HDMI</i> and choose <i>Teams HDMI Out</i> (Teams-to-HDMIOutput-Tool).</li>
    <li>Set up the connection: <b>host</b> <code>127.0.0.1</code> when Companion runs on the same PC, otherwise the IP address of the PC with the tool; <b>port</b> <code>8765</code>; <b>API token</b> only if one is set in the tool.</li>
    <li>In the tool, <i>Settings › Remote control (REST API)</i> must be switched on (default). If Companion runs on another computer, also switch on <i>Allow access from other computers in the network</i> (Windows may ask for a firewall permission) and preferably set a token.</li>
    <li>The <i>Presets</i> of the connection contain ready-made buttons: for each output one button per Teams input (red = program, green = signal), start/pause, cut/mix, <i>Start all</i>, <i>Pause all</i> and the saved presets. Just drag them onto your buttons.</li>
  </ol>
  <p><b>Without the module:</b> Companion's <i>Generic HTTP</i> module works as well, with GET requests such as <code>http://&lt;host&gt;:8765/api/outputs/1/program/2?token=…</code> (output 1 shows Teams input 2; <code>?token=…</code> only with a token). More commands are in the manual under <i>Remote control</i>. Feedback (red/green) is only available with the module.</p>
  <p class="meta">The module is built for the Companion module API 1.11 (Node 22 runtime) and needs a Companion version that can import modules. If Companion refuses the module, please report your Companion version.</p>
<?php endif; ?>
</section>

<footer>
  <span>© by Reto Haberthür</span>
  <a href="https://www.habster.ch/">habster.ch ↗</a>
  <span>Microsoft Teams is a trademark of Microsoft. Blackmagic Design, DeckLink and UltraStudio are trademarks of Blackmagic Design Pty. Ltd. NDI&reg; is a registered trademark of Vizrt NDI AB. This tool is not affiliated with Microsoft, Blackmagic Design or Vizrt.</span>
</footer>
</div>
</body>
</html>
