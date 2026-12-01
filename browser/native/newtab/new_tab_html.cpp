#include "new_tab_html.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPalette>
#include <QSettings>
#include <algorithm>
#include "core/engine_ui_profile.h"
#include "new_tab_shortcuts.h"
#include "core/search_engine_definition.h"
#include "i18n/i18n.h"
#include "i18n/language_manager.h"
#include "layout/browser_layout.h"

QString searchEnginePlaceholder(const QString &engine) {
  return dalinira::core::searchEnginePlaceholderText(engine);
}

namespace {

QString jsonStringLiteral(const QString &value) {
  const QByteArray array = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
  return QString::fromUtf8(array.mid(1, array.size() - 2));
}

QString jsonForInlineScript(const QJsonArray &values) {
  QString json = QString::fromUtf8(QJsonDocument(values).toJson(QJsonDocument::Compact));
  if (json.isEmpty()) json = QStringLiteral("[]");
  json.replace(QLatin1String("</"), QLatin1String("<\\/"));
  json.replace(QChar(0x2028), QStringLiteral("\\u2028"));
  json.replace(QChar(0x2029), QStringLiteral("\\u2029"));
  return json;
}
}  // namespace

QString newTabHtml(const QString &defaultEngine,
                   const QJsonArray &frequentSites,
                   const QJsonArray &bookmarks,
                   int recentDownloadCount,
                   bool showDownloadsCard,
                   const QString &managedBackgroundCapability,
                   NewTabTransport transport) {
  const QString google = (defaultEngine == QLatin1String("Google") || defaultEngine == QLatin1String("Brave Search") || defaultEngine == QLatin1String("Bing")) ? QStringLiteral(" selected") : QString();
  const QString duck = defaultEngine == QLatin1String("DuckDuckGo") ? QStringLiteral(" selected") : QString();
  const QString startpage = defaultEngine == QLatin1String("Startpage") ? QStringLiteral(" selected") : QString();
  const QString mojeek = defaultEngine == QLatin1String("Mojeek") ? QStringLiteral(" selected") : QString();

  const QString freqJson = jsonForInlineScript(frequentSites);
  const QString bkmkJson = jsonForInlineScript(bookmarks);
  const auto localizedSearchPlaceholder = [](const QString &engine) {
    return searchEnginePlaceholder(engine);
  };
  QString html = QString::fromUtf8(R"NTP(<!doctype html>
<html lang="{{i18n-lang}}" dir="ltr" data-theme="__THEME_MODE__">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>{{i18n:newtab.title}}</title>
<style>
:root{color-scheme:dark;--overlay:.38;--frequent-panel-alpha:.72;--frequent-icon-alpha:.82;--accent:#58a6c7;--accent-fg:#0b1620;--surface:#121a24;--surface-raised:#18222d;--card:#1b2632;--border:#344353;--text:#edf4fb;--muted:#9dafc1;--control-bg:#202838;--control-hover:#27354a;--control-border:#4b5970;--scrim:rgba(3,7,12,.22);--ntp-surface:#05080bdd;--ntp-surface-border:#334356;--ntp-surface-text:#f4f8fc;--ntp-surface-muted:#9dafc1;--ntp-surface-subtle:#7f93a8;--ntp-surface-hover:#24354a;--ntp-surface-shadow:0 8px 24px rgba(0,0,0,.32);--ntp-card-bg:#0c1422e8;--ntp-card-border:#2c3c53;--ntp-card-shadow:0 8px 24px rgba(0,0,0,.28);--ntp-card-icon-bg:#1b2b3e;--ntp-card-icon-fg:#72d4f2;--ntp-card-label:#b9c7d6;--ntp-card-hover:rgba(255,255,255,.09);--ntp-item-icon-bg:rgba(255,255,255,.10);--ntp-item-icon-fg:#edf4fb;--ntp-shortcut-icon-rgb:18,26,36;--ntp-shortcut-icon-fg:#edf4fb;--ntp-shortcut-icon-shadow:none;--ntp-customize-bg:#101827dd;--ntp-customize-border:#485469;--ntp-customize-hover:#1b2a3d;--ntp-customize-hover-border:#60748b;--ntp-customize-shadow:none;--ntp-scrollbar:#516274}
html[data-theme="light"]{color-scheme:light;--accent:#1873d1;--accent-fg:#ffffff;--surface:#ffffff;--surface-raised:#f4f7fb;--card:#f7f9fc;--border:#d4dde7;--text:#17212b;--muted:#526274;--control-bg:#eef2f7;--control-hover:#e2e9f2;--control-border:#c4d0dd;--scrim:rgba(15,23,36,.16);--ntp-surface:rgba(255,255,255,.94);--ntp-surface-border:#c8d3e0;--ntp-surface-text:#17212b;--ntp-surface-muted:#4c5d70;--ntp-surface-subtle:#5b6d80;--ntp-surface-hover:#e8f0f8;--ntp-surface-shadow:0 8px 26px rgba(15,23,42,.14);--ntp-card-bg:rgba(255,255,255,.93);--ntp-card-border:#cfd9e4;--ntp-card-shadow:0 8px 24px rgba(15,23,42,.13);--ntp-card-icon-bg:#e6f1fc;--ntp-card-icon-fg:#1873d1;--ntp-card-label:#334155;--ntp-card-hover:rgba(24,115,209,.10);--ntp-item-icon-bg:rgba(15,23,42,.08);--ntp-item-icon-fg:#1f2d3d;--ntp-shortcut-icon-rgb:255,255,255;--ntp-shortcut-icon-fg:#17212b;--ntp-shortcut-icon-shadow:0 3px 10px rgba(15,23,42,.14),inset 0 0 0 1px rgba(15,23,42,.09);--ntp-customize-bg:rgba(255,255,255,.92);--ntp-customize-border:#c4d0dd;--ntp-customize-hover:#eef2f7;--ntp-customize-hover-border:#9fb0c2;--ntp-customize-shadow:0 4px 14px rgba(15,23,42,.12);--ntp-scrollbar:#94a3b8}
*{box-sizing:border-box}
html{overflow-x:hidden;overflow-y:auto;overscroll-behavior:none;scrollbar-width:none}
body{margin:0;min-height:100vh;background-color:#07111f;background-image:var(--new-tab-background,url('dalinira-flow-blue.png'));background-position:center;background-size:cover;background-attachment:fixed;background-repeat:no-repeat;color:#fff;font:14px system-ui,sans-serif}
body.plain,body.background-hidden{background-color:#0b1420;background-image:none}
body.customization-open{overflow:hidden}
body:before{content:'';position:fixed;inset:0;background:rgba(2,8,18,var(--overlay));pointer-events:none}
button,input,select{font:inherit}
button{color:inherit}
[hidden]{display:none!important}
.page{position:relative;width:min(760px,calc(100% - 32px));margin:clamp(18px,3vh,32px) auto;text-align:center}
.clock-widget{position:relative;z-index:5;margin:0 auto 20px;text-align:center;transition:opacity .2s ease}.clock{font-size:clamp(54px,7vw,82px);font-weight:300;letter-spacing:-.06em}.date{margin:10px 0 0;color:#d4ddec}
.clock-widget.position-top-left,.clock-widget.position-top-right,.clock-widget.position-bottom-left,.clock-widget.position-bottom-right{position:fixed;z-index:5;margin:0;width:max-content;max-width:calc(100vw - 68px)}
.clock-widget.position-top-left{left:34px;top:30px;text-align:left}.clock-widget.position-top-right{right:82px;top:30px;text-align:right}.clock-widget.position-bottom-left{left:34px;bottom:30px;text-align:left}.clock-widget.position-bottom-right{right:34px;bottom:30px;text-align:right}
.clock-widget.style-digital .clock{padding:12px 18px;border:1px solid #ffffff2c;border-radius:12px;background:#07101ddd;box-shadow:0 10px 28px #0006;color:#7fe7ff;font-family:"DejaVu Sans Mono",ui-monospace,monospace;font-size:clamp(42px,6vw,68px);font-weight:700;letter-spacing:.04em;text-shadow:0 0 16px #24badb88}
.clock-widget.style-minimal .clock{font-size:clamp(48px,6.5vw,74px);font-weight:650;letter-spacing:-.04em;text-shadow:0 4px 18px #000b}.clock-widget.style-minimal .date{text-transform:uppercase;font-size:11px;font-weight:700;letter-spacing:.14em}
.analog-clock{--clock-num-radius:54px;display:none;position:relative;width:150px;height:150px;margin:0 auto;border:5px solid #e8f0f6;border-radius:50%;background:radial-gradient(circle at 50% 42%,#283441,#0c141e 72%);box-shadow:0 10px 30px #0009,inset 0 0 0 2px #ffffff25}.clock-widget.style-wall .analog-clock{display:block}.clock-widget.style-wall .clock{position:absolute;width:1px;height:1px;overflow:hidden;clip-path:inset(50%)}.analog-clock:after{content:'';position:absolute;left:50%;top:50%;z-index:4;width:10px;height:10px;border-radius:50%;background:#63c8ea;transform:translate(-50%,-50%);box-shadow:0 0 0 3px #0d2633}.clock-mark{position:absolute;left:50%;top:50%;color:#eaf2f8;font:700 12px system-ui,sans-serif;line-height:1;transform:translate(-50%,-50%) rotate(var(--deg,0deg)) translateY(calc(-1 * var(--clock-num-radius))) rotate(calc(-1 * var(--deg,0deg)));user-select:none;pointer-events:none}.mark-12{--deg:0deg}.mark-1{--deg:30deg}.mark-2{--deg:60deg}.mark-3{--deg:90deg}.mark-4{--deg:120deg}.mark-5{--deg:150deg}.mark-6{--deg:180deg}.mark-7{--deg:210deg}.mark-8{--deg:240deg}.mark-9{--deg:270deg}.mark-10{--deg:300deg}.mark-11{--deg:330deg}.clock-hand{position:absolute;left:50%;bottom:50%;z-index:2;width:4px;border-radius:4px;background:#e9f2f7;transform-origin:50% 100%}.clock-hand.hour{height:38px}.clock-hand.minute{height:53px;width:3px}.clock-hand.second{z-index:3;height:57px;width:2px;background:#5fd6f4}.clock-widget.style-wall .date{text-align:center}
.modern-analog-clock{display:none;position:relative;width:150px;height:150px;margin:0 auto;border:3px solid #ff9d42;border-radius:50%;background:radial-gradient(circle at 50% 50%,#1a2432,#0a0f16 85%);box-shadow:0 12px 35px #000b,0 0 20px #ff9d4233}.clock-widget.style-modern-analog .modern-analog-clock{display:block}.clock-widget.style-modern-analog .clock{position:absolute;width:1px;height:1px;overflow:hidden;clip-path:inset(50%)}.modern-tick{position:absolute;left:50%;top:50%;width:2px;height:8px;background:#7e92a8;transform-origin:50% 68px;transform:translate(-50%,-68px) rotate(var(--deg,0deg))}.modern-tick.tick-12,.modern-tick.tick-3,.modern-tick.tick-6,.modern-tick.tick-9{height:12px;width:3px;background:#ff9d42}.tick-12{--deg:0deg}.tick-1{--deg:30deg}.tick-2{--deg:60deg}.tick-3{--deg:90deg}.tick-4{--deg:120deg}.tick-5{--deg:150deg}.tick-6{--deg:180deg}.tick-7{--deg:210deg}.tick-8{--deg:240deg}.tick-9{--deg:270deg}.tick-10{--deg:300deg}.tick-11{--deg:330deg}.modern-analog-clock:after{content:'';position:absolute;left:50%;top:50%;z-index:4;width:10px;height:10px;border-radius:50%;background:#ff9d42;transform:translate(-50%,-50%);box-shadow:0 0 0 2px #0a0f16}.clock-hand.modern-hour{height:40px;width:4px;background:#f0f5fa;border-radius:3px}.clock-hand.modern-minute{height:55px;width:3px;background:#d8e4f0;border-radius:2px}.clock-hand.modern-second{height:58px;width:2px;background:#ff9d42;z-index:3}.clock-widget.style-modern-analog .date{text-align:center}
.clock-widget.style-neon .clock{padding:14px 24px;border:2px solid #ff2a85aa;border-radius:18px;background:#0c0616dd;box-shadow:0 12px 35px #000c,0 0 25px #ff2a8544,inset 0 0 15px #8a2be233;color:#fff;font-family:"DejaVu Sans Mono",ui-monospace,monospace;font-size:clamp(46px,6.2vw,70px);font-weight:700;letter-spacing:.05em;text-shadow:0 0 10px #ff2a85,0 0 25px #8a2be2}.clock-widget.style-neon .date{color:#e096ff;text-shadow:0 0 10px #e096ff66;font-weight:600}
.clock-widget.style-flip .clock{display:inline-block;padding:12px 24px;border:1px solid #3d4f66;border-radius:14px;background:linear-gradient(180deg,#1c2432 49%,#0f141d 51%);box-shadow:0 14px 35px #000b,inset 0 1px 0 #ffffff2a,inset 0 -1px 0 #00000080;color:#edf4fc;font-family:ui-monospace,monospace;font-size:clamp(48px,6.5vw,74px);font-weight:800;letter-spacing:.06em;text-shadow:0 2px 4px #000}.clock-widget.style-flip .date{letter-spacing:.06em;font-weight:600}
.brand{position:relative;z-index:20;width:36px;height:36px;margin:0 auto 10px;display:grid;place-items:center;background:transparent;transition:width .2s ease,height .2s ease,transform .2s ease}
.page.search-focused .brand{width:112px;height:112px;transform:translateY(20px)}
.brand img{display:block;width:100%;height:100%;object-fit:contain;filter:drop-shadow(0 8px 16px #0008)}
.suggestion-list{position:absolute;left:0;right:0;top:calc(100% + 8px);padding:6px;background:#111b29;border:1px solid #354b62;border-radius:16px;max-height:380px;overflow:auto;box-shadow:0 12px 32px #0008}
.suggestion-row{display:flex;align-items:center;width:100%;border-radius:10px;background:transparent;color:#e5efff}
.suggestion-row[aria-selected="true"],.suggestion-row:hover{background:#253e56}.suggestion-action{display:flex;align-items:center;gap:12px;min-width:0;flex:1;border:0;background:transparent;color:inherit;padding:10px 14px;text-align:left;text-decoration:none;font:inherit;cursor:pointer}.suggestion-action img{width:20px;height:20px;flex-shrink:0;object-fit:contain}.suggestion-action span{overflow:hidden;text-overflow:ellipsis;white-space:nowrap}.suggestion-remove{display:grid;place-items:center;width:34px;height:34px;flex:0 0 34px;margin-right:5px;border:0;border-radius:8px;background:transparent;color:#9fb0c2;text-decoration:none;cursor:pointer}.suggestion-remove:hover,.suggestion-remove:focus-visible{background:#172b3e;color:#fff;outline:0}.suggestion-remove svg{width:17px;height:17px;fill:none;stroke:currentColor;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round}
.search{position:relative;z-index:20;display:flex;width:min(420px,100%);height:48px;margin:0 auto;border:1px solid var(--ntp-surface-border);border-radius:12px;background:var(--ntp-surface);box-shadow:var(--ntp-surface-shadow);backdrop-filter:blur(14px);overflow:visible;transition:width .2s ease,height .2s ease,transform .2s ease,box-shadow .2s ease,background .18s ease,border-color .18s ease}
.page.search-focused .search{width:min(620px,100%);height:56px;transform:translateY(20px);box-shadow:0 14px 35px rgba(0,0,0,.28)}
.search>.search-icon{width:38px;flex:0 0 38px;display:grid;place-items:center;padding-left:5px;transition:width .2s ease,flex-basis .2s ease}
.search>.search-icon img{width:22px;height:22px;object-fit:contain;transition:width .2s ease,height .2s ease}
.page.search-focused .search>.search-icon{width:48px;flex-basis:48px}
.page.search-focused .search>.search-icon img{width:30px;height:30px}
.search input{flex:1;min-width:0;border:0;outline:0;background:transparent;color:var(--ntp-surface-text);padding:0 13px 0 2px;font-size:14px}
.search input::placeholder{color:var(--ntp-surface-muted)}
.page.search-focused .search input{font-size:16px}
.engine-picker{position:relative;align-self:center;margin:0 8px 0 0;height:38px}
.engine-current,.engine-option{border:0;background:transparent;cursor:pointer}
.engine-current{width:40px;height:38px;border-left:1px solid var(--ntp-surface-border);display:grid;place-items:center;border-radius:0 8px 8px 0}
.engine-menu{position:absolute;right:0;top:46px;z-index:21;display:flex;flex-direction:column;gap:2px;min-width:158px;padding:6px;border:1px solid #334356;border-radius:12px;background:#101722;box-shadow:0 10px 25px #0009}
.engine-option{width:100%;height:36px;border-radius:8px;display:flex;align-items:center;gap:10px;padding:0 8px;color:#fff;text-align:left}
.engine-option:hover,.engine-current:hover{background:var(--ntp-surface-hover)}
.engine-current:focus-visible,.engine-option:focus-visible{outline:2px solid var(--accent);outline-offset:1px}
.engine-logo{display:grid;place-items:center;width:22px;height:22px}
.engine-logo img{display:block;width:22px;height:22px;object-fit:contain}
.engine-option-label{font-size:13px;line-height:22px}
.top-sites-strip{position:relative;margin-top:24px;transition:opacity .2s ease,transform .2s ease,visibility 0s linear 0s}
.page.search-focused .top-sites-strip{opacity:0;transform:translateY(-10px);visibility:hidden;pointer-events:none;transition:opacity .18s ease,transform .2s ease,visibility 0s linear .2s}
.shortcuts{display:flex;flex-wrap:wrap;justify-content:center;gap:4px 0;max-width:580px;margin:0 auto;overflow:visible;padding:4px 2px 8px}
.shortcut-wrap{position:relative;width:112px;min-width:112px;flex:0 0 112px;transition:transform 210ms cubic-bezier(.2,.9,.3,1)}
.shortcut{display:flex;flex-direction:column;align-items:center;justify-content:flex-start;box-sizing:border-box;text-decoration:none;font:inherit;width:112px;height:112px;border:0;border-radius:4px;background:transparent;color:#fff;cursor:pointer;padding:16px 8px 10px;text-align:center;user-select:none;transition:background .16s ease}
.shortcut-wrap:hover,.shortcut-wrap:focus-within{background:rgba(255,255,255,calc(var(--frequent-panel-alpha)*.18));border-radius:4px}.shortcut:hover{background:rgba(255,255,255,calc(var(--frequent-panel-alpha)*.18))}.shortcut-wrap .shortcut:hover{background:transparent}
.shortcut:focus-visible{outline:2px solid var(--accent);outline-offset:2px}
.shortcut-icon{display:flex;align-items:center;justify-content:center;width:48px;height:48px;min-width:48px;min-height:48px;margin:0 auto 16px;border-radius:50%;background:rgba(var(--ntp-shortcut-icon-rgb),var(--frequent-icon-alpha));color:var(--ntp-shortcut-icon-fg);box-shadow:var(--ntp-shortcut-icon-shadow);backdrop-filter:blur(10px);font-family:inherit;font-size:24px;font-weight:500;line-height:1;overflow:hidden;box-sizing:border-box;transition:background .18s ease,color .18s ease,box-shadow .18s ease}
.shortcut-icon img{display:block;width:24px;height:24px;object-fit:contain;border:0;pointer-events:none;-webkit-user-drag:none;user-select:none}
.shortcut-name{display:block;width:100%;max-width:88px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-family:inherit;font-size:13px;line-height:1.3;text-align:center;color:#edf4fb}
.shortcut-more{position:absolute;z-index:3;right:2px;top:4px;width:28px;height:28px;display:flex;align-items:center;justify-content:center;padding:0;border:0;border-radius:50%;background:transparent;color:#edf4fb;cursor:pointer;opacity:0;pointer-events:none}.shortcut-wrap:hover .shortcut-more,.shortcut-wrap:focus-within .shortcut-more{opacity:1;pointer-events:auto}.shortcut-more svg{display:block;width:18px;height:18px;fill:currentColor;pointer-events:none}.shortcut-more:hover{background:#ffffff20}.shortcut-more:focus-visible{outline:2px solid var(--accent)}
body.shortcut-dragging,body.shortcut-dragging *{cursor:grabbing!important;user-select:none!important}
.shortcut-wrap.dragging{position:relative;z-index:30;opacity:.94;pointer-events:none;transform:translate3d(var(--drag-x,0px),var(--drag-y,0px),0) scale(1.08);transition:none!important;filter:drop-shadow(0 12px 22px rgba(0,0,0,.42))}
.shortcut-wrap.dragging .shortcut-more{opacity:0!important}
.shortcut-pin-dot{position:absolute;left:10px;top:10px;z-index:2;width:7px;height:7px;border-radius:50%;background:var(--accent);box-shadow:0 0 0 2px rgba(7,17,31,.65);pointer-events:none}
.widget-list{margin:8px 0 0;padding:0;list-style:none;display:flex;flex-direction:column;gap:3px;min-width:0;width:100%}.widget-list li{margin:0;min-width:0;width:100%}.widget-item-btn{display:flex;align-items:center;gap:8px;width:100%;min-width:0;max-width:100%;padding:5px 6px;border:0;border-radius:7px;background:transparent;color:var(--ntp-surface-text);font-size:12px;text-align:left;cursor:pointer;overflow:hidden;transition:background .14s ease}.widget-item-btn:hover{background:var(--ntp-card-hover)}.widget-item-icon{width:18px;height:18px;border-radius:4px;display:inline-flex;align-items:center;justify-content:center;flex:0 0 18px;background:var(--ntp-item-icon-bg);color:var(--ntp-item-icon-fg);font-size:10px;font-weight:600;overflow:hidden}.widget-favicon{display:block;width:16px;height:16px;object-fit:contain;border:0}.widget-item-title{min-width:0;flex:1 1 auto;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}.widget-item-host{color:var(--ntp-surface-subtle);font-size:11px;flex:0 1 auto;max-width:86px;margin-left:auto;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}.cards.size-compact .widget-item-host{max-width:68px}.widget-empty{color:var(--ntp-surface-subtle);font-size:12px;margin:6px 0 0}
.cards article.widget-list-card{display:block;padding:14px 16px}.widget-header{display:flex;align-items:center;gap:10px;min-width:0}.widget-header .card-icon{flex:0 0 auto}.widget-header .card-copy{flex:1 1 auto;min-width:0}.widget-action-btn{flex:0 0 auto;margin-left:auto;width:28px;height:28px;padding:0;border:0;border-radius:8px;background:transparent;color:var(--ntp-card-label);display:grid;place-items:center;cursor:pointer;transition:background .14s ease,color .14s ease,opacity .14s ease}.widget-action-btn svg{width:16px;height:16px;fill:none;stroke:currentColor;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round;pointer-events:none}.widget-action-btn:hover:not(:disabled){background:var(--ntp-card-hover);color:var(--ntp-surface-text)}.widget-action-btn:focus-visible{outline:2px solid var(--accent);outline-offset:1px}.widget-action-btn:disabled{opacity:.38;cursor:default}.widget-clear-icon-btn{display:inline-grid;place-items:center;padding:0!important}.widget-clear-icon-btn svg{width:14px;height:14px;fill:none;stroke:currentColor;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round;pointer-events:none}.widget-order-btns{display:flex;gap:4px;align-items:center}.widget-order-btns button{min-width:30px;height:28px;padding:0 7px;border:1px solid var(--control-border);border-radius:7px;background:var(--control-bg);color:var(--text);cursor:pointer;font-size:11px}.widget-order-btns button:hover:not(:disabled){background:var(--control-hover)}.widget-order-btns button:disabled{opacity:.4;cursor:default}
.color-picker-wrap{display:flex;align-items:center;gap:10px}.color-picker-input{width:42px;height:34px;padding:2px;border:1px solid var(--control-border);border-radius:8px;background:var(--control-bg);cursor:pointer}
.shortcut-menu{position:fixed;z-index:105;min-width:160px;padding:6px 0;background:var(--surface);border:1px solid #405064;border-radius:6px;box-shadow:0 4px 14px #0007;text-align:left}.shortcut-menu button{display:block;width:100%;border:0;background:transparent;color:var(--text);font:inherit;text-align:left;padding:10px 18px;cursor:pointer}.shortcut-menu button:hover,.shortcut-menu button:focus{background:#ffffff15;outline:none}
.shortcut-dialog-overlay{position:fixed;inset:0;z-index:110;display:grid;place-items:center;padding:16px;background:rgba(3,7,12,.65)}
.shortcut-dialog{box-sizing:border-box;width:min(480px,100%);padding:24px;border-radius:16px;border:1px solid #405064;background:var(--surface);color:var(--text);box-shadow:0 24px 70px #000b;text-align:left}
.shortcut-dialog h2{margin:0 0 20px;font-size:18px}.shortcut-dialog label{display:block;margin:14px 0 8px;font-size:13px}.shortcut-dialog input{box-sizing:border-box;width:100%;padding:12px;border:1px solid #526174;border-radius:6px;background:#253142;color:var(--text);font:inherit}.shortcut-dialog input:focus{outline:2px solid var(--accent)}
.shortcut-dialog-actions{display:flex;justify-content:flex-end;gap:10px;margin-top:24px}.shortcut-dialog-actions button{padding:9px 18px;border:1px solid #526174;border-radius:20px;background:#253142;color:var(--text);font:inherit;cursor:pointer}.shortcut-dialog-actions button:disabled{opacity:.45;cursor:default}.shortcut-dialog-actions button:focus-visible{outline:2px solid var(--accent)}.shortcut-dialog-error{min-height:1em;margin:10px 0 0;color:#ffb4ab;font-size:13px}
.cards{position:relative;display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,200px),240px));justify-content:center;gap:10px;max-width:540px;margin:18px auto 0;transition:opacity .2s ease,transform .2s ease,visibility 0s linear 0s}
.cards.size-compact{grid-template-columns:repeat(auto-fit,minmax(min(100%,190px),232px));max-width:500px;gap:9px}
.cards.size-medium{grid-template-columns:repeat(auto-fit,minmax(min(100%,240px),295px));max-width:630px;gap:12px}
.cards.size-large{grid-template-columns:repeat(auto-fit,minmax(min(100%,290px),1fr));max-width:740px;gap:14px}
.cards.pos-left,.cards.pos-right{position:fixed;top:var(--cards-side-top,84px);z-index:6;margin:0;display:flex;flex-direction:column;align-items:stretch;justify-content:flex-start;width:264px;max-width:calc(100vw - 44px);max-height:calc(100vh - var(--cards-side-top,84px) - var(--cards-side-bottom,24px));overflow-x:hidden;overflow-y:auto;padding:2px;scrollbar-width:thin;scrollbar-color:var(--ntp-scrollbar) transparent}
.cards.pos-left{left:22px}
.cards.pos-right{right:22px}
.cards.pos-left.size-medium,.cards.pos-right.size-medium{width:296px}
.cards.pos-left.size-large,.cards.pos-right.size-large{width:332px}
.cards.pos-left article,.cards.pos-right article{flex:0 0 auto;width:100%}
@media(max-width:1080px){.cards.pos-left,.cards.pos-right{position:relative;inset:auto;transform:none;display:grid;justify-content:center;width:auto;max-height:none;overflow:visible;padding:0;margin:18px auto 0}}
.page.search-focused .cards{opacity:0;transform:translateY(-10px);visibility:hidden;pointer-events:none;transition:opacity .18s ease,transform .2s ease,visibility 0s linear .2s}
.cards article{display:grid;grid-template-columns:30px minmax(0,1fr);align-items:center;gap:10px;min-width:0;max-width:100%;min-height:54px;padding:9px 12px;text-align:left;background:var(--ntp-card-bg);color:var(--ntp-surface-text);border:1px solid var(--ntp-card-border);box-shadow:var(--ntp-card-shadow);backdrop-filter:blur(14px);border-radius:14px;overflow:hidden;transition:background .18s ease,border-color .18s ease,color .18s ease}
.cards.size-medium article{grid-template-columns:36px minmax(0,1fr);gap:12px;min-height:68px;padding:12px 14px;border-radius:16px}
.cards.size-large article{grid-template-columns:40px minmax(0,1fr);gap:14px;min-height:82px;padding:15px 17px;border-radius:18px}
.cards.size-compact article.widget-list-card{padding:10px 12px}.cards.size-medium article.widget-list-card{padding:12px 14px}.cards.size-large article.widget-list-card{padding:14px 16px}
.card-icon{display:grid;place-items:center;width:30px;height:30px;border-radius:9px;background:var(--ntp-card-icon-bg);color:var(--ntp-card-icon-fg)}.card-icon svg{width:17px;height:17px;fill:none;stroke:currentColor;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round}
.cards.size-medium .card-icon{width:36px;height:36px;border-radius:11px}.cards.size-medium .card-icon svg{width:20px;height:20px}
.cards.size-large .card-icon{width:40px;height:40px;border-radius:12px}.cards.size-large .card-icon svg{width:22px;height:22px}
.card-copy{min-width:0;overflow:hidden}.card-value{display:block;color:var(--ntp-surface-text);font-size:16px;line-height:1.15;font-variant-numeric:tabular-nums}.cards.size-medium .card-value{font-size:18px}.cards.size-large .card-value{font-size:21px}
.card-label{display:block;margin-top:2px;color:var(--ntp-card-label);font-size:11.5px;line-height:1.25;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}.cards.size-medium .card-label{font-size:12.5px}.cards.size-large .card-label{font-size:13.5px}
.card-detail{display:block;margin-top:1px;color:var(--ntp-surface-subtle);font-size:10.5px;line-height:1.2;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}.cards.size-large .card-detail{font-size:11.5px}
.customize{position:fixed;z-index:40;right:22px;top:22px;width:44px;height:44px;border:1px solid var(--ntp-customize-border);border-radius:14px;background:var(--ntp-customize-bg);box-shadow:var(--ntp-customize-shadow);backdrop-filter:blur(12px);cursor:pointer;display:grid;place-items:center;transition:background .15s,border-color .15s,transform .15s}
.customize img{width:20px;height:20px}
.customize:hover{background:var(--ntp-customize-hover);border-color:var(--ntp-customize-hover-border)}
.customize:active{transform:scale(.96)}
.customize:focus-visible{outline:2px solid var(--accent);outline-offset:2px}
.customization-overlay{position:fixed;z-index:100;inset:0;padding:8px;display:flex;justify-content:flex-end;align-items:stretch;background:var(--scrim)}
.customization-modal{width:min(392px,calc(100vw - 16px));height:calc(100vh - 16px);min-height:0;display:flex;flex-direction:column;overflow:hidden;text-align:left;background:var(--surface);border:1px solid var(--border);border-radius:16px;box-shadow:-12px 0 40px rgba(0,0,0,.38);color:var(--text);animation:drawerIn .18s ease-out}
@keyframes drawerIn{from{transform:translateX(24px);opacity:.85}to{transform:translateX(0);opacity:1}}
@media(prefers-reduced-motion:reduce){.customization-modal{animation:none}}
.modal-header{height:56px;flex:0 0 56px;display:flex;align-items:center;gap:8px;padding:0 14px 0 18px;border-bottom:1px solid var(--border)}
.modal-header h2{margin:0;flex:1;font-size:16px;font-weight:650;letter-spacing:-.01em}
.modal-back,.modal-close{width:32px;height:32px;border:0;border-radius:8px;background:transparent;color:var(--text);cursor:pointer;display:grid;place-items:center;flex:none}
.modal-back svg{width:18px;height:18px;fill:none;stroke:currentColor;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
.modal-close img{width:16px;height:16px}
.modal-back:hover,.modal-close:hover{background:var(--control-hover)}
.modal-back:focus-visible,.modal-close:focus-visible{outline:2px solid var(--accent);outline-offset:1px}
.modal-body{display:flex;flex-direction:column;min-height:0;flex:1}
.modal-content{min-width:0;flex:1;overflow:auto;padding:16px 18px 22px;scrollbar-color:#516274 transparent}
.drawer-section{margin-bottom:20px}
.drawer-section:last-child{margin-bottom:0}
.drawer-section-label{margin:0 0 10px;font-size:12px;font-weight:650;color:var(--muted);letter-spacing:.02em;text-transform:uppercase}
.drawer-list{display:flex;flex-direction:column;gap:4px}
.drawer-row{min-height:44px;padding:6px 10px;border-radius:10px;display:flex;align-items:center;justify-content:space-between;gap:10px;transition:background .12s ease}
.drawer-row:hover{background:rgba(255,255,255,.04)}
.drawer-row-main{display:flex;align-items:center;gap:10px;min-width:0;flex:1}
.drawer-row-icon{width:18px;height:18px;opacity:.82;flex:none}
.drawer-row-label{font-size:14px;font-weight:500;color:var(--text);cursor:pointer;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.drawer-row-actions{display:flex;align-items:center;gap:8px;flex:none}
.drawer-nav-btn{width:100%;min-height:44px;padding:8px 10px;border:0;border-radius:10px;background:transparent;color:var(--text);cursor:pointer;display:flex;align-items:center;justify-content:space-between;gap:10px;font:inherit;font-size:14px;font-weight:500;text-align:left;transition:background .12s ease}
.drawer-nav-btn:hover{background:var(--control-hover)}
.drawer-nav-btn:focus-visible{outline:2px solid var(--accent);outline-offset:1px}
.drawer-sub-btn{width:30px;height:30px;border:0;border-radius:8px;background:transparent;color:var(--muted);cursor:pointer;display:grid;place-items:center;flex:none}
.drawer-sub-btn:hover{background:var(--control-hover);color:var(--text)}
.drawer-sub-btn:focus-visible{outline:2px solid var(--accent);outline-offset:1px}
.drawer-chevron{width:16px;height:16px;fill:none;stroke:currentColor;stroke-width:2;stroke-linecap:round;stroke-linejoin:round;opacity:.75;flex:none}
.drawer-count-badge{min-width:22px;height:22px;padding:0 7px;border-radius:999px;background:var(--control-bg);border:1px solid var(--border);color:var(--muted);font-size:11.5px;font-weight:600;display:inline-flex;align-items:center;justify-content:center}
.drawer-footer{flex:0 0 auto;padding:12px 18px;border-top:1px solid var(--border);display:flex;align-items:center;justify-content:space-between;gap:10px;background:var(--surface)}
.drawer-reset-btn,.drawer-settings-btn{display:inline-flex;align-items:center;gap:8px;height:34px;padding:0 14px;border:1px solid var(--control-border);border-radius:999px;background:var(--control-bg);color:var(--text);font:inherit;font-size:12.5px;font-weight:550;cursor:pointer;transition:background .14s,border-color .14s}
.drawer-reset-btn:hover,.drawer-settings-btn:hover{background:var(--control-hover);border-color:var(--accent)}
.drawer-reset-btn svg{width:14px;height:14px;fill:none;stroke:currentColor;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
.drawer-settings-btn img{width:15px;height:15px;opacity:.9;flex:none}
/* Hexagonal theme swatches & Firefox Nightly-style gallery */
.drawer-box-btn{width:100%;min-height:42px;margin-top:12px;padding:0 14px;border:1px solid var(--control-border);border-radius:10px;background:var(--control-bg);color:var(--text);cursor:pointer;display:flex;align-items:center;justify-content:space-between;gap:10px;font:inherit;font-size:13.5px;font-weight:550;text-align:left;transition:background .14s,border-color .14s}
.drawer-box-btn:hover{background:var(--control-hover);border-color:var(--accent)}
.drawer-box-btn:focus-visible{outline:2px solid var(--accent);outline-offset:2px}
.hex-theme-row{display:grid;grid-template-columns:repeat(6,minmax(0,1fr));gap:8px;justify-items:center;padding:4px 0 2px}
.hex-theme-grid{display:grid;grid-template-columns:repeat(6,minmax(0,1fr));gap:10px 6px;justify-items:center;padding:4px 0 8px}
.hex-swatch-item{display:flex;flex-direction:column;align-items:center;gap:4px;min-width:0;width:100%}
.hex-swatch{position:relative;width:48px;height:52px;padding:0;border:0;background:transparent;cursor:pointer;display:grid;place-items:center;border-radius:10px;transition:transform .14s ease,filter .14s ease}
.hex-swatch:hover{transform:translateY(-2px) scale(1.06)}
.hex-swatch:active{transform:scale(.97)}
.hex-swatch:focus-visible{outline:2px solid var(--accent);outline-offset:3px}
.hex-swatch-ring{display:grid;place-items:center;width:46px;height:50px;padding:3px;background:rgba(255,255,255,.28);clip-path:polygon(50% 0%,93.3% 25%,93.3% 75%,50% 100%,6.7% 75%,6.7% 25%);transition:background .14s ease,transform .14s ease}
.hex-swatch-inner{display:block;width:100%;height:100%;padding:2px;background:var(--surface);clip-path:polygon(50% 0%,93.3% 25%,93.3% 75%,50% 100%,6.7% 75%,6.7% 25%)}
.hex-swatch-fill{display:block;width:100%;height:100%;background:var(--hex-fill,#58a6c7);clip-path:polygon(50% 0%,93.3% 25%,93.3% 75%,50% 100%,6.7% 75%,6.7% 25%)}
.hex-swatch[aria-pressed="true"] .hex-swatch-ring,.hex-swatch.active .hex-swatch-ring{background:var(--accent);transform:scale(1.04)}
.hex-swatch[aria-pressed="true"],.hex-swatch.active{filter:drop-shadow(0 0 6px color-mix(in srgb,var(--accent) 55%,transparent))}
html[data-theme="light"] .hex-swatch-ring{background:rgba(15,23,42,.24)}
html[data-theme="light"] .hex-swatch[aria-pressed="true"] .hex-swatch-ring,html[data-theme="light"] .hex-swatch.active .hex-swatch-ring{background:var(--accent)}
.hex-swatch-caption{font-size:10.5px;color:var(--muted);max-width:56px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;text-align:center}
.theme-live-preview{margin:14px 0 6px;padding:10px;border:1px solid var(--border);border-radius:12px;background:var(--card)}
.theme-preview-chrome{display:flex;align-items:center;gap:6px;padding:6px 8px;border-radius:8px;background:var(--pv-window,#1c1b22);border:1px solid var(--pv-border,#3c4043)}
.theme-preview-tab{height:16px;padding:0 10px;border-radius:6px 6px 0 0;background:var(--pv-card,#2b2a33);border-top:2px solid var(--pv-accent,#58a6c7);font-size:10px;line-height:14px;color:var(--pv-text,#edf4fb);font-weight:600}
.theme-preview-bar{margin-top:6px;padding:6px 9px;border-radius:8px;background:var(--pv-card,#2b2a33);border:1px solid var(--pv-border,#3c4043);display:flex;align-items:center;justify-content:space-between;gap:8px;font-size:11.5px;color:var(--pv-text,#edf4fb)}
.theme-preview-pill{height:10px;width:44px;border-radius:999px;background:linear-gradient(90deg,var(--pv-grad1,#1d4ed8),var(--pv-grad2,#38bdf8))}
.custom-theme-list{display:flex;flex-direction:column;gap:8px;margin-top:8px}
.custom-theme-row{display:flex;align-items:center;gap:10px;padding:6px 8px;border:1px solid var(--border);border-radius:10px;background:var(--card)}
.custom-theme-row .hex-swatch{width:38px;height:42px;flex:none}
.custom-theme-row .hex-swatch-ring{width:36px;height:40px}
.custom-theme-name{flex:1;min-width:0;font-size:13px;font-weight:550;color:var(--text);overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.custom-theme-actions{display:flex;gap:4px;flex:none}
.custom-theme-actions button{height:28px;padding:0 9px;border:1px solid var(--control-border);border-radius:7px;background:var(--control-bg);color:var(--text);font-size:11.5px;cursor:pointer}
.custom-theme-actions button:hover{background:var(--control-hover);border-color:var(--accent)}
.custom-theme-builder{margin-top:12px;padding:12px;border:1px solid var(--border);border-radius:12px;background:var(--card);display:flex;flex-direction:column;gap:10px}
.custom-theme-builder label{font-size:12px;color:var(--muted);display:block;margin-bottom:4px}
.custom-theme-name-input{width:100%;height:34px;padding:0 10px;border:1px solid var(--control-border);border-radius:8px;background:var(--surface);color:var(--text);font:inherit;font-size:13px}
.custom-theme-name-input:focus{outline:2px solid var(--accent);outline-offset:1px}
.ct-color-grid{display:grid;grid-template-columns:1fr 1fr;gap:8px}
.ct-color-field{display:flex;align-items:center;justify-content:space-between;gap:6px;padding:6px 8px;border:1px solid var(--border);border-radius:8px;background:var(--surface)}
.ct-color-field span{font-size:11.5px;color:var(--text);overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.ct-color-field input[type=color]{width:30px;height:24px;padding:1px;border:1px solid var(--control-border);border-radius:6px;background:transparent;cursor:pointer;flex:none}
.ct-contrast-badge{font-size:11.5px;padding:5px 9px;border-radius:8px;background:var(--control-bg);color:var(--muted);border:1px solid var(--border)}
.ct-builder-actions{display:flex;justify-content:flex-end;gap:8px}
/* Wallpaper 3x3 category grid (Firefox Nightly style) */
.wp-toggle-row{padding-left:2px;padding-right:2px;margin-bottom:8px}
.wp-toggle-row .drawer-row-main{gap:10px}
.wp-cat-grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:10px 8px}
.wp-cat-tile{display:flex;flex-direction:column;align-items:center;gap:5px;padding:0;border:0;background:transparent;color:var(--text);cursor:pointer;text-align:center;min-width:0}
.wp-cat-tile:focus-visible{outline:2px solid var(--accent);outline-offset:3px;border-radius:10px}
.wp-cat-thumb{position:relative;width:100%;aspect-ratio:16/10;border-radius:10px;border:1.5px solid var(--border);overflow:hidden;background:var(--control-bg);background-size:cover;background-position:center;display:grid;place-items:center;transition:transform .14s ease,border-color .14s ease,box-shadow .14s ease}
.wp-cat-tile:hover .wp-cat-thumb{transform:translateY(-1px);border-color:var(--accent)}
.wp-cat-tile.active .wp-cat-thumb,.wp-cat-tile[aria-pressed="true"] .wp-cat-thumb{border-color:var(--accent);box-shadow:0 0 0 2px color-mix(in srgb,var(--accent) 45%,transparent)}
.wp-cat-tile.wp-upload-tile .wp-cat-thumb{border-style:dashed;border-color:var(--control-border);font-size:24px;font-weight:300;color:var(--muted)}
.wp-cat-label{font-size:11.5px;font-weight:500;color:var(--text);max-width:100%;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.wp-cat-tabs-wrap{display:flex;align-items:center;gap:4px;margin-bottom:10px}
.wp-cat-tabs{flex:1;min-width:0;display:flex;gap:6px;overflow-x:auto;padding:2px 2px;scrollbar-width:none;scroll-behavior:smooth}
.wp-cat-tabs::-webkit-scrollbar{display:none}
.wp-cat-scroll-btn{flex:0 0 auto;width:26px;height:26px;padding:0;border:1px solid var(--control-border);border-radius:50%;background:var(--control-bg);color:var(--text);font-size:15px;line-height:1;display:grid;place-items:center;cursor:pointer;transition:background .14s,border-color .14s}
.wp-cat-scroll-btn:hover{background:var(--control-hover);border-color:var(--accent)}
.wp-cat-scroll-btn[hidden]{display:none}
.wp-cat-tab{flex:0 0 auto;height:30px;padding:0 11px;border:1px solid var(--control-border);border-radius:999px;background:var(--control-bg);color:var(--text);font-size:12px;font-weight:550;cursor:pointer;transition:background .14s,border-color .14s}
.wp-cat-tab:hover{background:var(--control-hover)}
.wp-cat-tab.active,.wp-cat-tab[aria-selected="true"]{background:var(--accent);border-color:var(--accent);color:var(--accent-fg)}
.wp-items-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:10px;margin-bottom:14px}
.wp-item-card{position:relative;min-height:92px;padding:0;border:1.5px solid var(--border);border-radius:10px;overflow:hidden;background:var(--control-bg);background-size:cover;background-position:center;cursor:pointer;text-align:left;transition:border-color .14s,transform .14s,box-shadow .14s}
.wp-item-card:hover{transform:translateY(-1px);border-color:var(--accent)}
.wp-item-card.selected,.wp-item-card[aria-pressed="true"]{border-color:var(--accent);box-shadow:0 0 0 2px color-mix(in srgb,var(--accent) 45%,transparent)}
.wp-item-card.selected:after,.wp-item-card[aria-pressed="true"]:after{content:'✓';position:absolute;right:7px;top:7px;width:22px;height:22px;display:grid;place-items:center;border-radius:50%;background:var(--accent);color:var(--accent-fg);font-size:12px;font-weight:700;box-shadow:0 2px 6px rgba(0,0,0,.35)}
.wp-item-label{position:absolute;left:7px;right:7px;bottom:6px;padding:4px 7px;border-radius:6px;background:rgba(7,16,29,.76);color:#f4f8fc;font-size:11.5px;font-weight:600;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.wp-user-card{position:relative;border:1.5px solid var(--border);border-radius:10px;overflow:hidden;background:var(--card);display:flex;flex-direction:column}
.wp-user-card.selected{border-color:var(--accent);box-shadow:0 0 0 2px color-mix(in srgb,var(--accent) 45%,transparent)}
.wp-user-select{position:relative;width:100%;height:84px;padding:0;border:0;background:var(--control-bg);cursor:pointer;overflow:hidden}
.wp-user-select img{display:block;width:100%;height:100%;object-fit:cover}
.wp-user-bar{display:flex;align-items:center;gap:4px;padding:5px 7px;background:var(--card);border-top:1px solid var(--border)}
.wp-user-name{flex:1;min-width:0;font-size:11px;color:var(--text);overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.wp-user-bar button{height:22px;padding:0 6px;border:1px solid var(--control-border);border-radius:5px;background:var(--control-bg);color:var(--text);font-size:10.5px;cursor:pointer}
.wp-user-bar button:hover{background:var(--control-hover);border-color:var(--accent)}
.category-panel h3{margin:0 0 4px;font-size:15px}
.category-intro{margin:0 0 12px;color:var(--muted);font-size:12.5px;line-height:1.4}
.settings-card{overflow:hidden;border:1px solid var(--border);border-radius:12px;background:var(--card)}
.setting-row{min-height:54px;padding:11px 14px;display:flex;align-items:center;justify-content:space-between;gap:14px;border-top:1px solid var(--border)}
.setting-row:first-child{border-top:0}
.setting-row.slider-row{display:block}
.setting-copy{min-width:0;flex:1}
.setting-title{display:block;font-weight:600;color:var(--text);line-height:1.35}
.setting-description{display:block;margin-top:4px;color:var(--muted);font-size:12px;line-height:1.45}
.switch{position:relative;flex:0 0 auto;width:42px;height:24px}
.switch input{position:absolute;width:1px;height:1px;opacity:0}
.switch-track{position:absolute;inset:0;border:1px solid #566778;border-radius:15px;background:#303c48;cursor:pointer;transition:.15s}
.switch-track:after{content:'';position:absolute;width:16px;height:16px;left:3px;top:3px;border-radius:50%;background:#cad5df;transition:.15s}
.switch input:checked+.switch-track{border-color:var(--accent);background:var(--accent)}
.switch input:checked+.switch-track:after{transform:translateX(18px);background:#fff}
.switch input:focus-visible+.switch-track{outline:2px solid var(--accent);outline-offset:2px}
.range-line{display:grid;grid-template-columns:minmax(120px,1fr) 48px;align-items:center;gap:14px;margin-top:14px}
input[type=range]{width:100%;height:24px;min-height:24px;margin:0;accent-color:var(--accent);cursor:pointer}
input[type=range]:focus-visible{outline:2px solid var(--accent);outline-offset:4px;border-radius:8px}
.value{color:#c4d2df;text-align:right;font-variant-numeric:tabular-nums}
.themes{display:flex;flex:0 0 auto;gap:7px}
.themes button{min-width:66px;height:34px;padding:0 12px;border:1px solid #4b5970;border-radius:8px;background:#202838;color:#d8e1ec;cursor:pointer;font-weight:600}
.themes button:hover{color:#fff;background:#27354a;border-color:var(--accent)}
.themes button.active{color:var(--text);background:color-mix(in srgb,var(--accent) 26%,var(--control-bg));border-color:var(--accent)}
.themes button:focus-visible{outline:2px solid var(--accent);outline-offset:1px}
.setting-row.theme-switch-row{flex-direction:column;align-items:stretch;gap:12px}
.app-theme-switch{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:4px;padding:4px;border-radius:999px;border:1px solid rgba(255,255,255,.24);background:#121822}
.app-theme-switch button{display:inline-flex;align-items:center;justify-content:center;gap:8px;min-width:0;height:36px;padding:0 12px;border:0;border-radius:999px;background:transparent;color:#eef3f9;font:inherit;font-size:13px;font-weight:600;cursor:pointer;transition:background .16s ease,color .16s ease}
.app-theme-switch button svg{width:16px;height:16px;flex-shrink:0;fill:none;stroke:currentColor;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round;pointer-events:none}
.app-theme-switch button:hover:not(.active){background:rgba(255,255,255,.08);color:#ffffff}
.app-theme-switch button.active,.app-theme-switch button[aria-pressed="true"]{background:var(--accent);color:var(--accent-fg)}
.app-theme-switch button:focus-visible{outline:2px solid var(--accent);outline-offset:2px}
.preset-choice-grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:8px;margin-top:11px}.preset-choice-grid.choice-row-grid{margin-top:0}.preset-choice{min-height:36px;padding:6px 10px;border:1px solid #4b5970;border-radius:8px;background:#202838;color:#d8e1ec;cursor:pointer;font-size:13px;font-weight:600}.preset-choice:hover{background:#27354a;border-color:var(--accent)}.preset-choice.active{color:var(--text);background:color-mix(in srgb,var(--accent) 26%,var(--control-bg));border-color:var(--accent)}.preset-choice:focus-visible{outline:2px solid var(--accent);outline-offset:1px}
.background-grid{display:grid;grid-template-columns:1fr 1fr;gap:14px;margin-top:15px}
.background-card{position:relative;min-height:118px;padding:0;overflow:hidden;border:1px solid #4b5970;border-radius:8px;background:#202838;color:#d8e1ec;cursor:pointer;text-align:left}
.background-card img{display:block;width:100%;height:116px;object-fit:cover}
.background-card .background-label{position:absolute;left:9px;right:9px;bottom:8px;padding:7px 9px;border-radius:8px;background:#07101ddd;font-weight:600}
.background-card:hover{border-color:var(--accent)}.background-card.selected,.background-card[aria-pressed="true"]{border-color:var(--accent);box-shadow:inset 0 0 0 1px var(--accent)}.background-card.selected:after,.background-card[aria-pressed="true"]:after{content:'✓';position:absolute;right:9px;top:9px;width:25px;height:25px;display:grid;place-items:center;border-radius:50%;background:var(--accent);border:1px solid var(--accent);color:var(--accent-fg);font-weight:700}
.background-card:focus-visible{outline:2px solid var(--accent);outline-offset:2px}
.upload-card{display:grid;place-items:center;align-content:center;gap:7px;border:1px dashed #60758a;background:#17232f}.upload-card:hover{border-color:var(--accent);background:#1d2d3b}.upload-card .upload-icon{width:35px;height:35px;fill:none;stroke:#e9f2fa;stroke-width:1.7;stroke-linecap:round;stroke-linejoin:round}.upload-card strong{font-size:15px}.upload-card span{color:var(--muted);font-size:12px}
.background-section-title{margin:20px 0 9px;color:#dce7f1;font-size:14px;font-weight:600}.color-background-card{min-height:104px;background:var(--card-background);box-shadow:inset 0 0 0 1px #ffffff12}.color-background-card:hover{transform:translateY(-1px);box-shadow:inset 0 0 0 1px #ffffff2b,0 8px 20px #0005}.color-background-card .background-label{background:#07101dcc;text-shadow:0 1px 3px #000}
.background-actions{display:flex;justify-content:flex-end;margin-top:12px}.background-status{margin:10px 0 0;color:#a9bacb;font-size:12px;min-height:18px}.background-status.error{color:#ff9ca5}
.radio-list{display:grid}.radio-option{min-height:58px;padding:10px 14px;display:flex;align-items:center;gap:12px;border-top:1px solid #303e4c;cursor:pointer}.radio-option:first-child{border-top:0}.radio-option:hover{background:#202d39}.radio-option input{accent-color:var(--accent)}.radio-option img{width:25px;height:25px;object-fit:contain}.radio-copy{display:flex;flex-direction:column;gap:2px}.radio-copy small{color:var(--muted)}
.radio-option:has(input:focus-visible){outline:2px solid var(--accent);outline-offset:-3px}
.setting-select{min-width:180px;height:38px;padding:0 34px 0 11px;border:1px solid #46576a;border-radius:9px;background:#151f29;color:#e9f0f7}
.setting-select:hover,.setting-select:focus{border-color:var(--accent);outline:0}
.restore{min-height:38px;padding:0 13px;border:1px solid #4c6075;border-radius:9px;background:#202d3a;color:#e5edf5;cursor:pointer}
.restore:hover:not(:disabled){background:#293a49;border-color:var(--accent)}
.restore:focus-visible{outline:2px solid var(--accent);outline-offset:2px}
.restore:disabled{opacity:.45;cursor:default}
.clock-choice-grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(124px,1fr));gap:10px;margin-top:8px}
.clock-card{display:flex;flex-direction:column;align-items:center;justify-content:space-between;height:98px;padding:8px;border-radius:12px;border:1px solid #ffffff18;background:#111a26;cursor:pointer;transition:border-color .18s,transform .15s,box-shadow .18s,background .18s;user-select:none}
.clock-card:hover{border-color:#ffffff38;background:#162333;transform:translateY(-2px)}
.clock-card.active,.clock-card[aria-pressed="true"]{border:2px solid var(--accent);background:color-mix(in srgb,var(--accent) 18%,#111a26);box-shadow:0 4px 16px color-mix(in srgb,var(--accent) 30%,transparent)}
.clock-card-preview{display:flex;align-items:center;justify-content:center;width:100%;height:54px;border-radius:8px;background:#080e15;overflow:hidden;position:relative}
.clock-card-label{font-size:12px;font-weight:600;color:#d8e5f2;margin-top:4px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.preview-time{font-family:system-ui,sans-serif;font-size:15px;color:#fff}
.preview-time-classic{font-weight:300;letter-spacing:-.03em}
.preview-time-digital{font-family:"DejaVu Sans Mono",monospace;font-size:12px;font-weight:700;color:#7fe7ff;text-shadow:0 0 6px #24badb88;padding:3px 6px;background:#07101d;border-radius:6px;border:1px solid #ffffff20}
.preview-time-minimal{font-size:16px;font-weight:700;letter-spacing:-.04em}
.preview-time-neon{font-family:"DejaVu Sans Mono",monospace;font-size:12px;font-weight:700;color:#ff3388;text-shadow:0 0 6px #ff3388,0 0 12px #9900ff;padding:3px 6px;border:1px solid #ff338866;border-radius:6px;background:#0e0517}
.preview-time-flip{display:inline-block;padding:3px 6px;border-radius:6px;background:linear-gradient(180deg,#1e2430 49%,#0d121a 51%);border:1px solid #36445a;font-family:monospace;font-size:12px;font-weight:800;color:#eaf2fa;letter-spacing:.04em}
.mini-wall-face{position:relative;width:42px;height:42px;border-radius:50%;border:2px solid #e8f0f6;background:radial-gradient(circle at 50% 42%,#283441,#0c141e 72%);box-shadow:inset 0 0 4px #000}
.mini-modern-face{position:relative;width:42px;height:42px;border-radius:50%;border:2px solid #ff9d42;background:#0c1219;box-shadow:0 0 8px #ff9d4233}
.mini-hand{position:absolute;left:50%;bottom:50%;border-radius:2px;transform-origin:50% 100%}
.mini-hour{height:11px;width:2px;background:#e9f2f7;z-index:2}
.mini-minute{height:15px;width:1.5px;background:#e9f2f7;z-index:2}
.mini-second{height:17px;width:1px;background:#5fd6f4;z-index:3}
.mini-h-orange{background:#f0f5fa}
.mini-s-orange{background:#ff9d42}
.m-tick{position:absolute;left:50%;top:50%;width:1px;height:3px;background:#ff9d42;transform-origin:50% 19px}
.m-t12{transform:translate(-50%,-19px) rotate(0deg)}
.m-t3{transform:translate(-50%,-19px) rotate(90deg)}
.m-t6{transform:translate(-50%,-19px) rotate(180deg)}
.m-t9{transform:translate(-50%,-19px) rotate(270deg)}
@media(max-width:680px){.customization-modal{width:min(380px,100vw)}.category-sidebar{padding:8px 12px;gap:5px}.category-button{padding:0 9px;gap:6px}.modal-content{padding:16px 16px 24px}.setting-row{gap:12px;padding:12px 14px}.setting-select{min-width:140px}.shortcuts{justify-content:center;gap:4px 0}.shortcut-wrap{width:112px;min-width:112px}.clock-widget.position-top-left,.clock-widget.position-bottom-left{left:14px}.clock-widget.position-top-right,.clock-widget.position-bottom-right{right:14px}.clock-widget.position-top-left,.clock-widget.position-top-right{top:76px}.clock-widget.position-bottom-left,.clock-widget.position-bottom-right{bottom:14px}.analog-clock{width:120px;height:120px;--clock-num-radius:43px}.clock-mark{font-size:10px}.clock-hand.hour{height:30px}.clock-hand.minute{height:42px}.clock-hand.second{height:46px}}
@media(max-width:520px){.customization-modal{width:100vw;border-radius:0;border-left:0}.modal-header{padding-left:17px}.modal-header h2{font-size:17px}.category-sidebar{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:4px}.category-button{width:100%;min-width:0;padding:0 10px}.category-button span{overflow:hidden;text-overflow:ellipsis;white-space:nowrap}.modal-content{padding:16px 14px 24px}.setting-row{align-items:flex-start;flex-wrap:wrap}.setting-row>.switch,.setting-row>.themes,.setting-row>.setting-select,.setting-row>.restore{margin-left:auto}.background-grid,.cards{grid-template-columns:1fr}.customize{right:12px}}
/* Compact background honeycomb. The button and label remain unclipped. */
.background-grid:has(.color-background-card){grid-template-columns:repeat(auto-fit,minmax(88px,1fr));gap:16px 10px}
.color-background-card{display:flex;flex-direction:column;align-items:center;gap:7px;min-height:0;padding:3px;background:transparent;border:0;border-radius:8px;overflow:visible;text-align:center;box-shadow:none}
.color-background-card:before{content:'';display:block;flex:none;width:76px;height:66px;background:var(--card-background);clip-path:polygon(25% 0,75% 0,100% 50%,75% 100%,25% 100%,0 50%);transition:filter .15s}
.color-background-card .background-label{position:static;display:block;padding:0;background:none;color:#d8e1ec;text-shadow:none;font-size:12px;line-height:1.3;overflow-wrap:anywhere;max-width:100%}
.color-background-card:hover{transform:none;background:transparent;box-shadow:none}.color-background-card:hover:before{filter:brightness(1.2)}
.color-background-card.selected,.color-background-card[aria-pressed=true]{background:color-mix(in srgb,var(--accent) 14%,transparent);box-shadow:0 0 0 2px var(--accent)}
.color-background-card.selected:after,.color-background-card[aria-pressed=true]:after{right:calc(50% - 10px);top:24px;width:20px;height:20px;font-size:12px}
.color-background-card:focus-visible{outline:2px solid #a1def5;outline-offset:3px}
/* Corner clocks keep their corner. Where one would collide with the search
   box, logo or shortcuts at the current viewport, the page's own layout check
   first shrinks it in its corner (--clock-scale >= .5); only if that is not
   enough does it take a lane in the normal flow above the search box
   (.clock-inline). Short pages stay vertically reachable. */
.clock-widget.position-top-left,.clock-widget.position-top-right,.clock-widget.position-bottom-left,.clock-widget.position-bottom-right{transform:scale(var(--clock-scale,1))}
.clock-widget.position-top-left{transform-origin:top left}.clock-widget.position-top-right{transform-origin:top right}.clock-widget.position-bottom-left{transform-origin:bottom left}.clock-widget.position-bottom-right{transform-origin:bottom right}
.page .clock-widget.clock-inline{position:relative;inset:auto;width:max-content;max-width:100%;margin:0 auto 20px;text-align:center;transform:none}
/* Light theme: all New Tab surfaces (search box, widget cards, shortcut icons,
   customize button, clock cards, drawer, menus, dialogs) follow the central
   light palette even when a wallpaper or gradient is active. Plain canvas uses
   dark-on-light text, while wallpaper labels keep high contrast at rest and
   switch to dark text on frosted light hover tiles. */
html[data-theme="light"] body.plain,html[data-theme="light"] body.background-hidden{background-color:#f4f7fb;color:#17212b}
html[data-theme="light"] body.plain:before,html[data-theme="light"] body.background-hidden:before{background:rgba(244,247,251,var(--overlay))}
html[data-theme="light"] body.plain .clock,html[data-theme="light"] body.background-hidden .clock{color:#17212b}
html[data-theme="light"] body.plain .date,html[data-theme="light"] body.background-hidden .date{color:#526274}
html[data-theme="light"] body.plain .shortcut,html[data-theme="light"] body.background-hidden .shortcut,html[data-theme="light"] body.plain .shortcut-name,html[data-theme="light"] body.background-hidden .shortcut-name,html[data-theme="light"] body.plain .shortcut-more,html[data-theme="light"] body.background-hidden .shortcut-more{color:#17212b;text-shadow:none}
html[data-theme="light"] body.plain .shortcut-wrap:hover,html[data-theme="light"] body.background-hidden .shortcut-wrap:hover,html[data-theme="light"] body.plain .shortcut-wrap:focus-within,html[data-theme="light"] body.background-hidden .shortcut-wrap:focus-within{background:rgba(24,115,209,calc(var(--frequent-panel-alpha)*.12))}
html[data-theme="light"] body.plain .shortcut-more:hover,html[data-theme="light"] body.background-hidden .shortcut-more:hover{background:rgba(23,33,43,.08)}
html[data-theme="light"] body:not(.plain):not(.background-hidden) .shortcut-name{color:#ffffff;text-shadow:0 1px 4px rgba(0,0,0,.6)}
html[data-theme="light"] body:not(.plain):not(.background-hidden) .shortcut-wrap:hover,html[data-theme="light"] body:not(.plain):not(.background-hidden) .shortcut-wrap:focus-within{background:rgba(255,255,255,calc(var(--frequent-panel-alpha)*.88));box-shadow:0 6px 18px rgba(15,23,42,.14)}
html[data-theme="light"] body:not(.plain):not(.background-hidden) .shortcut-wrap:hover .shortcut-name,html[data-theme="light"] body:not(.plain):not(.background-hidden) .shortcut-wrap:focus-within .shortcut-name,html[data-theme="light"] body:not(.plain):not(.background-hidden) .shortcut-wrap:hover .shortcut-more,html[data-theme="light"] body:not(.plain):not(.background-hidden) .shortcut-wrap:focus-within .shortcut-more{color:#17212b;text-shadow:none}
html[data-theme="light"] body:not(.plain):not(.background-hidden) .shortcut-wrap:hover .shortcut-more:hover,html[data-theme="light"] body:not(.plain):not(.background-hidden) .shortcut-wrap:focus-within .shortcut-more:hover{background:rgba(15,23,42,.10)}
html[data-theme="light"] .shortcut-add:hover{background:rgba(255,255,255,calc(var(--frequent-panel-alpha)*.88));color:#17212b}
html[data-theme="light"] .shortcut-add:hover .shortcut-name{color:#17212b;text-shadow:none}
html[data-theme="light"] body.plain .shortcut-add:hover,html[data-theme="light"] body.background-hidden .shortcut-add:hover{background:rgba(24,115,209,calc(var(--frequent-panel-alpha)*.12))}
html[data-theme="light"] .analog-clock{border-color:#cbd5e1;background:radial-gradient(circle at 50% 42%,#ffffff,#e8eff7 75%);box-shadow:0 10px 28px rgba(15,23,42,.18),inset 0 0 0 2px rgba(15,23,42,.05)}
html[data-theme="light"] .analog-clock:after{background:var(--accent);box-shadow:0 0 0 3px color-mix(in srgb,var(--accent) 16%,#ffffff)}
html[data-theme="light"] .clock-mark{color:#1e293b}
html[data-theme="light"] .clock-hand.hour,html[data-theme="light"] .clock-hand.minute{background:#1e293b}
html[data-theme="light"] .clock-hand.second{background:var(--accent)}
html[data-theme="light"] .clock-widget.style-digital .clock{background:rgba(255,255,255,.92);border-color:#cbd5e1;color:var(--accent);text-shadow:none;box-shadow:0 8px 24px rgba(15,23,42,.14)}
html[data-theme="light"] .clock-widget.style-flip .clock{background:linear-gradient(180deg,#ffffff 49%,#e8eff7 51%);border-color:#cbd5e1;color:#17212b;text-shadow:none;box-shadow:0 10px 24px rgba(15,23,42,.14)}
html[data-theme="light"] .customize img,html[data-theme="light"] .modal-close img,html[data-theme="light"] .drawer-row-icon,html[data-theme="light"] .drawer-settings-btn img{filter:invert(1) brightness(.35)}
html[data-theme="light"] .modal-content{scrollbar-color:#94a3b8 transparent}
html[data-theme="light"] .drawer-row:hover{background:rgba(15,23,42,.05)}
html[data-theme="light"] .suggestion-list,html[data-theme="light"] .engine-menu{background:#ffffff;border-color:#cbd5e1;box-shadow:0 12px 28px rgba(15,23,42,.14)}
html[data-theme="light"] .suggestion-row,html[data-theme="light"] .engine-option{color:#17212b}
html[data-theme="light"] .suggestion-row[aria-selected="true"],html[data-theme="light"] .suggestion-row:hover,html[data-theme="light"] .engine-option:hover{background:color-mix(in srgb,var(--accent) 12%,#ffffff)}
html[data-theme="light"] .suggestion-remove{color:#64748b}
html[data-theme="light"] .suggestion-remove:hover{background:color-mix(in srgb,var(--accent) 18%,#ffffff);color:#17212b}
html[data-theme="light"] .customization-modal{box-shadow:-12px 0 40px rgba(15,23,42,.18)}
html[data-theme="light"] .category-button[aria-selected=true]{background:color-mix(in srgb,var(--accent) 14%,#ffffff);border-color:var(--accent);color:var(--accent)}
html[data-theme="light"] .switch-track{background:#cbd5e1;border-color:#aebbc9}
html[data-theme="light"] .switch-track:after{background:#ffffff}
html[data-theme="light"] .switch input:checked+.switch-track{background:var(--accent);border-color:var(--accent)}
html[data-theme="light"] .value,html[data-theme="light"] .background-section-title,html[data-theme="light"] .color-background-card .background-label,html[data-theme="light"] .clock-card-label{color:#243343}
html[data-theme="light"] .themes button,html[data-theme="light"] .preset-choice,html[data-theme="light"] .restore,html[data-theme="light"] .setting-select{background:#ffffff;border-color:#c4d0dd;color:#17212b}
html[data-theme="light"] .themes button:hover,html[data-theme="light"] .preset-choice:hover,html[data-theme="light"] .restore:hover:not(:disabled){background:#eef2f7;border-color:var(--accent);color:#101820}
html[data-theme="light"] .themes button.active,html[data-theme="light"] .preset-choice.active{background:color-mix(in srgb,var(--accent) 14%,#ffffff);border-color:var(--accent);color:#17212b}
html[data-theme="light"] .app-theme-switch{background:#eef2f7;border-color:#c4d0dd}
html[data-theme="light"] .app-theme-switch button{color:#17212b}
html[data-theme="light"] .app-theme-switch button:hover:not(.active){background:rgba(15,23,42,.07);color:#0f172a}
html[data-theme="light"] .app-theme-switch button.active,html[data-theme="light"] .app-theme-switch button[aria-pressed="true"]{background:var(--accent);color:var(--accent-fg)}
html[data-theme="light"] .upload-card{background:#eef3f8;border-color:#a5b6c7;color:#17212b}
html[data-theme="light"] .upload-card .upload-icon{stroke:#17212b}
html[data-theme="light"] .upload-card:hover{background:#e4edf7;border-color:var(--accent)}
html[data-theme="light"] .background-card{border-color:#c4d0dd}
html[data-theme="light"] .background-card.selected,html[data-theme="light"] .background-card[aria-pressed="true"]{border-color:var(--accent);box-shadow:inset 0 0 0 1px var(--accent)}
html[data-theme="light"] .background-card.selected:after,html[data-theme="light"] .background-card[aria-pressed="true"]:after{background:var(--accent);border-color:var(--accent);color:var(--accent-fg)}
html[data-theme="light"] .color-background-card.selected,html[data-theme="light"] .color-background-card[aria-pressed=true]{background:color-mix(in srgb,var(--accent) 12%,#ffffff);box-shadow:0 0 0 2px var(--accent)}
html[data-theme="light"] .radio-option{border-top-color:#dde5ee}
html[data-theme="light"] .radio-option:hover{background:#eef3f8}
html[data-theme="light"] .clock-card{background:#ffffff;border-color:#d4dde7}
html[data-theme="light"] .clock-card:hover{background:#eef3f8;border-color:#a5b6c7}
html[data-theme="light"] .clock-card.active,html[data-theme="light"] .clock-card[aria-pressed="true"]{background:color-mix(in srgb,var(--accent) 14%,#ffffff);border-color:var(--accent);box-shadow:0 4px 14px color-mix(in srgb,var(--accent) 20%,transparent)}
html[data-theme="light"] .shortcut-menu,html[data-theme="light"] .shortcut-dialog{background:#ffffff;border-color:#cbd5e1;color:#17212b;box-shadow:0 16px 40px rgba(15,23,42,.18)}
html[data-theme="light"] .shortcut-menu button:hover,html[data-theme="light"] .shortcut-menu button:focus{background:#edf2f7}
html[data-theme="light"] .shortcut-dialog input,html[data-theme="light"] .shortcut-dialog-actions button{background:#f4f7fa;border-color:#c4d0dd;color:#17212b}
html[data-theme="light"] .shortcut-dialog-error{color:#b42318}
html[data-theme="light"] .shortcut-pin-dot{box-shadow:0 0 0 2px rgba(255,255,255,.88)}
html[data-theme="light"] .background-status{color:#526274}
html[data-theme="light"] .background-status.error{color:#b42318}
</style>
</head>
<body>
<button class="customize" id="customize" type="button" title="{{i18n:newtab.settings_tooltip}}" aria-label="{{i18n:newtab.open_settings}}" aria-haspopup="dialog" aria-controls="customization-modal" aria-expanded="false"><img src="icons/settings.svg" alt=""></button>

<div class="customization-overlay" id="customization-overlay" hidden>
  <section class="customization-modal" id="customization-modal" role="dialog" aria-modal="true" aria-labelledby="customization-title" tabindex="-1">
    <header class="modal-header">
      <button class="modal-back" id="customize-back-btn" type="button" hidden title="{{i18n:newtab.drawer_back}}" aria-label="{{i18n:newtab.drawer_back}}"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M15 18l-6-6 6-6"/></svg></button>
      <h2 id="customization-title" data-default-title="{{i18n:newtab.customize_title}}">{{i18n:newtab.customize_title}}</h2>
      <button class="modal-close" id="customization-close" type="button" title="{{i18n:common.close}}" aria-label="{{i18n:newtab.close_customization}}"><img src="icons/close.svg" alt=""></button>
    </header>
    <div class="modal-body">
      <div class="modal-content">
        <div id="customize-main-view">
          <div class="drawer-section">
            <h3 class="drawer-section-label">{{i18n:newtab.appearance_title}}</h3>
            <div class="hex-theme-row" id="quick-hex-themes" role="group" aria-label="{{i18n:newtab.appearance_title}}"></div>
            <button class="drawer-box-btn" id="open-themes-gallery" type="button" data-category="themes"><span>{{i18n:newtab.see_more_themes}}</span><svg class="drawer-chevron" viewBox="0 0 24 24" aria-hidden="true"><path d="M9 18l6-6-6-6"/></svg></button>
            <div id="quick-custom-themes-wrap" hidden>
              <h4 class="background-section-title">{{i18n:newtab.themes_custom}}</h4>
              <div class="hex-theme-row" id="quick-custom-hex-themes" role="group" aria-label="{{i18n:newtab.themes_custom}}"></div>
            </div>
          </div>
          <div class="drawer-section">
            <div class="drawer-row wp-toggle-row"><div class="drawer-row-main"><label class="switch"><input id="background-toggle" type="checkbox" aria-label="{{i18n:newtab.show_background_images}}"><span class="switch-track"></span></label><label class="drawer-row-label" for="background-toggle">{{i18n:newtab.wallpapers_title}}</label></div><button class="drawer-sub-btn" type="button" data-category="background" aria-label="{{i18n:newtab.drawer_wallpapers_manage}}"><svg class="drawer-chevron" viewBox="0 0 24 24" aria-hidden="true"><path d="M9 18l6-6-6-6"/></svg></button></div>
            <div class="wp-cat-grid" id="wallpaper-category-grid" role="group" aria-label="{{i18n:newtab.wallpapers_title}}">
              <button class="wp-cat-tile wp-upload-tile" type="button" data-wp-category="my-images"><span class="wp-cat-thumb" aria-hidden="true">+</span><span class="wp-cat-label">{{i18n:newtab.add_image}}</span></button>
              <button class="wp-cat-tile" type="button" data-wp-category="dalinira"><span class="wp-cat-thumb" id="wp-cat-preview-dalinira" style="background-image:url('dalinira-flow-blue.png')"></span><span class="wp-cat-label">{{i18n:newtab.wp_cat_dalinira}}</span></button>
              <button class="wp-cat-tile" type="button" data-wp-category="abstract"><span class="wp-cat-thumb" id="wp-cat-preview-abstract"></span><span class="wp-cat-label">{{i18n:newtab.wp_cat_abstract}}</span></button>
              <button class="wp-cat-tile" type="button" data-wp-category="space"><span class="wp-cat-thumb" id="wp-cat-preview-space"></span><span class="wp-cat-label">{{i18n:newtab.wp_cat_space}}</span></button>
              <button class="wp-cat-tile" type="button" data-wp-category="nature"><span class="wp-cat-thumb" id="wp-cat-preview-nature"></span><span class="wp-cat-label">{{i18n:newtab.wp_cat_nature}}</span></button>
              <button class="wp-cat-tile" type="button" data-wp-category="photography"><span class="wp-cat-thumb" id="wp-cat-preview-photography"></span><span class="wp-cat-label">{{i18n:newtab.wp_cat_photography}}</span></button>
              <button class="wp-cat-tile" type="button" data-wp-category="gradient"><span class="wp-cat-thumb" id="wp-cat-preview-gradient" style="background:linear-gradient(135deg,#5b1838,#c44b43 52%,#f0a13b)"></span><span class="wp-cat-label">{{i18n:newtab.wp_cat_gradient}}</span></button>
              <button class="wp-cat-tile" type="button" data-wp-category="colors"><span class="wp-cat-thumb" id="wp-cat-preview-colors" style="background:#7cc2ff"></span><span class="wp-cat-label">{{i18n:newtab.wp_cat_colors}}</span></button>
              <button class="wp-cat-tile" type="button" data-wp-category="minimal"><span class="wp-cat-thumb" id="wp-cat-preview-minimal"></span><span class="wp-cat-label">{{i18n:newtab.wp_cat_minimal}}</span></button>
            </div>
          </div>
          <div class="drawer-section">
            <h3 class="drawer-section-label">{{i18n:newtab.drawer_content}}</h3>
            <div class="drawer-list">
              <div class="drawer-row"><div class="drawer-row-main"><img class="drawer-row-icon" src="icons/search.svg" alt=""><label class="drawer-row-label" for="search-toggle">{{i18n:common.search}}</label></div><div class="drawer-row-actions"><label class="switch"><input id="search-toggle" type="checkbox" aria-label="{{i18n:newtab.show_search_box}}"><span class="switch-track"></span></label><button class="drawer-sub-btn" type="button" data-category="search" aria-label="{{i18n:common.search}}"><svg class="drawer-chevron" viewBox="0 0 24 24" aria-hidden="true"><path d="M9 18l6-6-6-6"/></svg></button></div></div>
              <div class="drawer-row"><div class="drawer-row-main"><img class="drawer-row-icon" src="icons/grid.svg" alt=""><label class="drawer-row-label" for="shortcuts-toggle">{{i18n:newtab.cat_top_sites}}</label></div><div class="drawer-row-actions"><label class="switch"><input id="shortcuts-toggle" type="checkbox" aria-label="{{i18n:newtab.show_top_sites}}"><span class="switch-track"></span></label><button class="drawer-sub-btn" type="button" data-category="topsites" aria-label="{{i18n:newtab.cat_top_sites}}"><svg class="drawer-chevron" viewBox="0 0 24 24" aria-hidden="true"><path d="M9 18l6-6-6-6"/></svg></button></div></div>
              <div class="drawer-row"><div class="drawer-row-main"><img class="drawer-row-icon" src="icons/clock.svg" alt=""><label class="drawer-row-label" for="clock-toggle">{{i18n:newtab.cat_clock}}</label></div><div class="drawer-row-actions"><label class="switch"><input id="clock-toggle" type="checkbox" aria-label="{{i18n:newtab.show_clock}}"><span class="switch-track"></span></label><button class="drawer-sub-btn" type="button" data-category="clock" aria-label="{{i18n:newtab.cat_clock}}"><svg class="drawer-chevron" viewBox="0 0 24 24" aria-hidden="true"><path d="M9 18l6-6-6-6"/></svg></button></div></div>
              <button class="drawer-nav-btn" type="button" data-category="cards"><span class="drawer-row-main"><img class="drawer-row-icon" src="icons/cards.svg" alt=""><span class="drawer-row-label">{{i18n:newtab.cat_cards}}</span></span><span class="drawer-row-actions"><span class="drawer-count-badge" id="cards-active-count">0</span><svg class="drawer-chevron" viewBox="0 0 24 24" aria-hidden="true"><path d="M9 18l6-6-6-6"/></svg></span></button>
            </div>
          </div>
        </div>
        <div id="customize-subpanel-view" hidden>
          <section class="category-panel" data-category-panel="themes" data-panel-title="{{i18n:newtab.themes_gallery_title}}" data-contrast-safe="{{i18n:newtab.theme_contrast_safe}}" data-contrast-auto="{{i18n:newtab.theme_contrast_auto}}" data-edit-label="{{i18n:newtab.edit_custom_theme}}" data-delete-label="{{i18n:common.remove}}" hidden>
            <div class="app-theme-switch" role="group" aria-label="{{i18n:newtab.app_theme}}">
              <button data-app-theme="light" type="button"><svg viewBox="0 0 24 24" aria-hidden="true"><circle cx="12" cy="12" r="4"/><path d="M12 2.5v2M12 19.5v2M2.5 12h2M19.5 12h2M5.3 5.3l1.4 1.4M17.3 17.3l1.4 1.4M5.3 18.7l1.4-1.4M17.3 6.7l1.4-1.4"/></svg><span>{{i18n:newtab.theme_light}}</span></button>
              <button data-app-theme="dark" type="button"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M20 14.5A8 8 0 1 1 9.5 4a6.5 6.5 0 0 0 10.5 10.5Z"/></svg><span>{{i18n:newtab.theme_dark}}</span></button>
              <button data-app-theme="system" type="button"><svg viewBox="0 0 24 24" aria-hidden="true"><rect x="4.5" y="5" width="15" height="10.5" rx="1.5"/><path d="M2.5 19h19"/></svg><span>{{i18n:newtab.theme_system}}</span></button>
            </div>
            <div class="theme-live-preview" id="theme-live-preview" aria-label="{{i18n:newtab.theme_preview}}">
              <div class="theme-preview-chrome"><span class="theme-preview-tab" id="theme-preview-name">{{i18n:newtab.theme_default}}</span></div>
              <div class="theme-preview-bar"><span>{{i18n:newtab.theme_preview}}</span><span class="theme-preview-pill"></span></div>
            </div>
            <h4 class="background-section-title">{{i18n:newtab.themes_classic}}</h4>
            <div class="hex-theme-grid" id="themes-grid-classic" role="group" aria-label="{{i18n:newtab.themes_classic}}"></div>
            <h4 class="background-section-title">{{i18n:newtab.themes_colorful}}</h4>
            <div class="hex-theme-grid" id="themes-grid-colorful" role="group" aria-label="{{i18n:newtab.themes_colorful}}"></div>
            <h4 class="background-section-title">{{i18n:newtab.themes_gradient}}</h4>
            <div class="hex-theme-grid" id="themes-grid-gradient" role="group" aria-label="{{i18n:newtab.themes_gradient}}"></div>
            <div id="themes-section-custom" hidden>
              <h4 class="background-section-title">{{i18n:newtab.themes_custom}}</h4>
              <div class="custom-theme-list" id="themes-list-custom"></div>
            </div>
            <button class="drawer-box-btn" id="toggle-custom-theme-builder" type="button"><span>+ {{i18n:newtab.create_custom_theme}}</span></button>
            <div class="custom-theme-builder" id="custom-theme-builder" hidden>
              <input id="custom-theme-id" type="hidden" value="">
              <div><label for="custom-theme-name">{{i18n:newtab.theme_name_label}}</label><input class="custom-theme-name-input" id="custom-theme-name" maxlength="48" placeholder="{{i18n:newtab.theme_name_placeholder}}"></div>
              <div class="ct-color-grid">
                <label class="ct-color-field"><span>{{i18n:newtab.theme_color_accent}}</span><input id="ct-accent" type="color" value="#58a6c7"></label>
                <label class="ct-color-field"><span>{{i18n:newtab.theme_color_accent2}}</span><input id="ct-accent2" type="color" value="#8ab4f8"></label>
                <label class="ct-color-field"><span>{{i18n:newtab.theme_color_bg}}</span><input id="ct-bg" type="color" value="#161f2e"></label>
                <label class="ct-color-field"><span>{{i18n:newtab.theme_color_text}}</span><input id="ct-text" type="color" value="#edf4fb"></label>
                <label class="ct-color-field"><span>{{i18n:newtab.theme_color_card}}</span><input id="ct-card" type="color" value="#202d40"></label>
                <label class="ct-color-field"><span>{{i18n:newtab.theme_color_border}}</span><input id="ct-border" type="color" value="#3b4f69"></label>
                <label class="ct-color-field"><span>{{i18n:newtab.theme_color_grad1}}</span><input id="ct-grad1" type="color" value="#1d4ed8"></label>
                <label class="ct-color-field"><span>{{i18n:newtab.theme_color_grad2}}</span><input id="ct-grad2" type="color" value="#38bdf8"></label>
              </div>
              <div class="ct-contrast-badge" id="ct-contrast-status">{{i18n:newtab.theme_contrast_safe}}</div>
              <div class="ct-builder-actions"><button class="restore" id="custom-theme-cancel" type="button">{{i18n:common.cancel}}</button><button class="restore" id="custom-theme-save" type="button">{{i18n:newtab.shortcut_done}}</button></div>
            </div>
          </section>
          <section class="category-panel" data-category-panel="background" data-panel-title="{{i18n:newtab.wallpapers_title}}" data-replace-label="{{i18n:newtab.wp_replace}}" data-remove-label="{{i18n:common.remove}}" data-empty-gallery="{{i18n:newtab.wp_my_images_empty}}" hidden>
            <div class="wp-cat-tabs-wrap">
              <button class="wp-cat-scroll-btn" id="wp-tabs-prev" type="button" aria-label="‹" hidden>&#8249;</button>
              <div class="wp-cat-tabs" id="wp-category-tabs" role="tablist" aria-label="{{i18n:newtab.wallpapers_title}}">
                <button class="wp-cat-tab" type="button" role="tab" data-wp-tab="dalinira">{{i18n:newtab.wp_cat_dalinira}}</button>
                <button class="wp-cat-tab" type="button" role="tab" data-wp-tab="abstract">{{i18n:newtab.wp_cat_abstract}}</button>
                <button class="wp-cat-tab" type="button" role="tab" data-wp-tab="space">{{i18n:newtab.wp_cat_space}}</button>
                <button class="wp-cat-tab" type="button" role="tab" data-wp-tab="nature">{{i18n:newtab.wp_cat_nature}}</button>
                <button class="wp-cat-tab" type="button" role="tab" data-wp-tab="photography">{{i18n:newtab.wp_cat_photography}}</button>
                <button class="wp-cat-tab" type="button" role="tab" data-wp-tab="gradient">{{i18n:newtab.wp_cat_gradient}}</button>
                <button class="wp-cat-tab" type="button" role="tab" data-wp-tab="colors">{{i18n:newtab.wp_cat_colors}}</button>
                <button class="wp-cat-tab" type="button" role="tab" data-wp-tab="minimal">{{i18n:newtab.wp_cat_minimal}}</button>
                <button class="wp-cat-tab" type="button" role="tab" data-wp-tab="my-images">{{i18n:newtab.wp_cat_my_images}}</button>
              </div>
              <button class="wp-cat-scroll-btn" id="wp-tabs-next" type="button" aria-label="›" hidden>&#8250;</button>
            </div>
            <div id="wp-category-items-wrap">
              <div class="wp-items-grid" id="wp-gallery-grid" aria-label="{{i18n:newtab.background_options}}"></div>
            </div>
            <div id="wp-colors-extras" hidden>
              <div class="background-grid" aria-label="{{i18n:newtab.solid_color_backgrounds}}">
                <button class="background-card color-background-card" style="--card-background:#2638b8" data-background="solid-indigo" type="button"><span class="background-label">{{i18n:newtab.color_indigo}}</span></button>
                <button class="background-card color-background-card" style="--card-background:#a51d83" data-background="solid-magenta" type="button"><span class="background-label">{{i18n:newtab.color_magenta}}</span></button>
                <button class="background-card color-background-card" style="--card-background:#087f78" data-background="solid-teal" type="button"><span class="background-label">{{i18n:newtab.color_turquoise}}</span></button>
                <button class="background-card color-background-card" style="--card-background:#a34420" data-background="solid-ember" type="button"><span class="background-label">{{i18n:newtab.color_ember}}</span></button>
                <button class="background-card color-background-card" style="--card-background:#1d7fd8" data-background="solid-sky" type="button"><span class="background-label">{{i18n:newtab.theme_blue}}</span></button>
                <button class="background-card color-background-card" style="--card-background:#334155" data-background="solid-slate" type="button"><span class="background-label">{{i18n:newtab.theme_dark_gray}}</span></button>
              </div>
              <div class="settings-card" style="margin-top:12px">
                <div class="setting-row"><div class="setting-copy"><label class="setting-title" for="custom-bg-color">{{i18n:newtab.custom_color}}</label></div><div class="color-picker-wrap"><input class="color-picker-input" id="custom-bg-color" type="color" value="#1e3a5f" aria-label="{{i18n:newtab.custom_color}}"></div></div>
              </div>
            </div>
            <div id="wp-my-images-panel" hidden>
              <div class="background-grid" aria-label="{{i18n:newtab.wp_cat_my_images}}">
                <button class="background-card upload-card" id="gallery-upload" type="button"><svg class="upload-icon" viewBox="0 0 32 32" aria-hidden="true"><path d="M16 21V5m0 0-6 6m6-6 6 6M7 18v7a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2v-7"/></svg><strong>{{i18n:newtab.upload_from_device}}</strong><span>{{i18n:newtab.upload_formats}}</span></button>
                <button class="background-card" id="custom-background-card" data-background="custom" type="button" hidden><img id="custom-background-thumbnail" alt="{{i18n:newtab.custom_preview}}"><span class="background-label">{{i18n:newtab.custom_background}}</span></button>
              </div>
              <div class="wp-items-grid" id="wp-user-gallery-list" style="margin-top:12px"></div>
              <div class="background-actions"><button class="restore" id="background-upload" type="button" hidden>{{i18n:newtab.upload_from_device}}</button><button class="restore" id="background-remove" type="button" hidden>{{i18n:newtab.remove_custom_image}}</button></div>
            </div>
            <p class="background-status" id="background-status" role="status" aria-live="polite"></p>
            <div class="settings-card" style="margin-top:12px">
              <div class="setting-row"><div class="setting-copy"><span class="setting-title">{{i18n:newtab.background_style}}</span></div><div class="themes" role="group" aria-label="{{i18n:newtab.background_style}}"><button data-theme="flow" type="button">Flow</button><button data-theme="plain" type="button">{{i18n:newtab.background_plain}}</button></div></div>
              <div class="setting-row theme-switch-row"><div class="setting-copy"><span class="setting-title">{{i18n:newtab.background_fit}}</span></div><div class="preset-choice-grid choice-row-grid" id="background-fit" role="group" aria-label="{{i18n:newtab.background_fit}}"><button class="preset-choice" data-background-fit="cover" type="button">{{i18n:newtab.fit_cover}}</button><button class="preset-choice" data-background-fit="contain" type="button">{{i18n:newtab.fit_contain}}</button><button class="preset-choice" data-background-fit="center" type="button">{{i18n:newtab.fit_center}}</button></div></div>
              <div class="setting-row slider-row"><div class="setting-copy"><label class="setting-title" for="dim">{{i18n:newtab.dim}}</label></div><div class="range-line"><input id="dim" type="range" min="0" max="80" step="5" aria-describedby="dim-value"><output class="value" id="dim-value"></output></div></div>
            </div>
            <button id="builtin-background-card" data-background="builtin" type="button" hidden><img src="dalinira-flow-blue.png" alt="Flow"></button>
          </section>
          <section class="category-panel" data-category-panel="search" data-panel-title="{{i18n:common.search}}" hidden>
            <div class="settings-card">
              <div class="radio-list" id="engine-radio-list" role="radiogroup" aria-label="{{i18n:settings.search.default_engine}}"><label class="radio-option"><input type="radio" name="custom-engine" value="Google"><img src="__GOOGLE_ENGINE_ICON__" alt=""><span class="radio-copy"><strong>Google</strong><small>{{i18n:newtab.engine_scope}}</small></span></label><label class="radio-option"><input type="radio" name="custom-engine" value="DuckDuckGo"><img src="__DUCKDUCKGO_ENGINE_ICON__" alt=""><span class="radio-copy"><strong>DuckDuckGo</strong><small>{{i18n:newtab.engine_scope}}</small></span></label><label class="radio-option"><input type="radio" name="custom-engine" value="Startpage"><img src="__STARTPAGE_ENGINE_ICON__" alt=""><span class="radio-copy"><strong>Startpage</strong><small>{{i18n:newtab.engine_scope}}</small></span></label><label class="radio-option"><input type="radio" name="custom-engine" value="Mojeek"><img src="__MOJEEK_ENGINE_ICON__" alt=""><span class="radio-copy"><strong>Mojeek</strong><small>{{i18n:newtab.engine_scope}}</small></span></label></div>
              <div class="setting-row"><div class="setting-copy"><label class="setting-title" for="suggestions-toggle">{{i18n:settings.search.suggestions}}</label></div><label class="switch"><input id="suggestions-toggle" type="checkbox" aria-label="{{i18n:settings.search.enable_suggestions}}"><span class="switch-track"></span></label></div>
            </div>
          </section>
          <section class="category-panel frequent-options" id="frequent-options" data-category-panel="topsites" data-panel-title="{{i18n:newtab.cat_top_sites}}" hidden>
            <div class="settings-card">
              <div class="radio-list" role="radiogroup" aria-label="{{i18n:newtab.top_sites_source}}"><label class="radio-option"><input type="radio" name="top-sites-source" value="frequent"><span class="radio-copy"><strong>{{i18n:newtab.source_frequent}}</strong></span></label><label class="radio-option"><input type="radio" name="top-sites-source" value="custom"><span class="radio-copy"><strong>{{i18n:newtab.source_custom}}</strong></span></label><label class="radio-option"><input type="radio" name="top-sites-source" value="bookmarks"><span class="radio-copy"><strong>{{i18n:newtab.source_bookmarks}}</strong></span></label></div>
              <div class="setting-row"><div class="setting-copy"><span class="setting-title">{{i18n:newtab.shortcut_rows}}</span></div><div class="themes" id="shortcut-rows" role="group" aria-label="{{i18n:newtab.shortcut_rows}}"><button data-shortcut-rows="1" type="button">{{i18n:newtab.rows_1}}</button><button data-shortcut-rows="2" type="button">{{i18n:newtab.rows_2}}</button></div></div>
              <div class="setting-row"><div class="setting-copy"><span class="setting-title">{{i18n:newtab.add_shortcut}}</span></div><button class="restore" id="customization-add-shortcut" type="button">{{i18n:newtab.add_shortcut}}</button></div>
              <div class="setting-row slider-row"><div class="setting-copy"><label class="setting-title" for="frequent-panel-opacity">{{i18n:settings.appearance.panel_opacity}}</label></div><div class="range-line"><input id="frequent-panel-opacity" type="range" min="0" max="100" aria-describedby="frequent-panel-value"><output class="value" id="frequent-panel-value"></output></div></div>
              <div class="setting-row slider-row"><div class="setting-copy"><label class="setting-title" for="frequent-icon-opacity">{{i18n:newtab.icon_background}}</label></div><div class="range-line"><input id="frequent-icon-opacity" type="range" min="0" max="100" aria-describedby="frequent-icon-value"><output class="value" id="frequent-icon-value"></output></div></div>
              <div class="setting-row"><div class="setting-copy"><span class="setting-title">{{i18n:settings.appearance.removed_sites}}</span></div><button class="restore" id="restore-frequent-sites" type="button">{{i18n:common.restore}}</button></div>
            </div>
          </section>
          <section class="category-panel" data-category-panel="clock" data-panel-title="{{i18n:newtab.cat_clock}}" hidden>
            <div class="settings-card">
              <div class="setting-row"><div class="setting-copy"><label class="setting-title" for="date-toggle">{{i18n:newtab.show_date}}</label></div><label class="switch"><input id="date-toggle" type="checkbox" aria-label="{{i18n:newtab.show_date}}"><span class="switch-track"></span></label></div>
              <div class="setting-row theme-switch-row"><div class="setting-copy"><span class="setting-title">{{i18n:newtab.clock_format}}</span></div><div class="preset-choice-grid choice-row-grid" id="clock-format" role="group" aria-label="{{i18n:newtab.clock_format}}"><button class="preset-choice" data-clock-format="auto" type="button">{{i18n:common.automatic}}</button><button class="preset-choice" data-clock-format="12" type="button">{{i18n:newtab.clock_12h}}</button><button class="preset-choice" data-clock-format="24" type="button">{{i18n:newtab.clock_24h}}</button></div></div>
            </div>
            <h4 class="background-section-title">{{i18n:newtab.clock_style}}</h4>
            <div class="clock-choice-grid" role="group" aria-label="{{i18n:newtab.clock_style}}">
              <button class="clock-card" data-clock-style="wall" type="button"><div class="clock-card-preview"><div class="mini-wall-face"><i class="mini-hand mini-hour"></i><i class="mini-hand mini-minute"></i><i class="mini-hand mini-second"></i></div></div><span class="clock-card-label">{{i18n:newtab.clock_wall}}</span></button>
              <button class="clock-card" data-clock-style="modern-analog" type="button"><div class="clock-card-preview"><div class="mini-modern-face"><span class="m-tick m-t12"></span><span class="m-tick m-t3"></span><span class="m-tick m-t6"></span><span class="m-tick m-t9"></span><i class="mini-hand mini-hour mini-h-orange"></i><i class="mini-hand mini-minute"></i><i class="mini-hand mini-second mini-s-orange"></i></div></div><span class="clock-card-label">{{i18n:newtab.clock_modern_analog}}</span></button>
              <button class="clock-card" data-clock-style="classic" type="button"><div class="clock-card-preview"><span class="preview-time preview-time-classic">10:42</span></div><span class="clock-card-label">{{i18n:newtab.clock_classic}}</span></button>
              <button class="clock-card" data-clock-style="digital" type="button"><div class="clock-card-preview"><span class="preview-time preview-time-digital">10:42</span></div><span class="clock-card-label">{{i18n:newtab.clock_digital}}</span></button>
              <button class="clock-card" data-clock-style="minimal" type="button"><div class="clock-card-preview"><span class="preview-time preview-time-minimal">10:42</span></div><span class="clock-card-label">{{i18n:newtab.clock_minimal}}</span></button>
              <button class="clock-card" data-clock-style="neon" type="button"><div class="clock-card-preview"><span class="preview-time preview-time-neon">10:42</span></div><span class="clock-card-label">{{i18n:newtab.clock_neon}}</span></button>
              <button class="clock-card" data-clock-style="flip" type="button"><div class="clock-card-preview"><span class="preview-time preview-time-flip">10:42</span></div><span class="clock-card-label">{{i18n:newtab.clock_flip}}</span></button>
            </div>
            <h4 class="background-section-title">{{i18n:newtab.clock_position}}</h4>
            <div class="preset-choice-grid" role="group" aria-label="{{i18n:newtab.clock_position}}"><button class="preset-choice" data-clock-position="auto" type="button">{{i18n:common.automatic}}</button><button class="preset-choice" data-clock-position="center" type="button">{{i18n:newtab.position_center}}</button><button class="preset-choice" data-clock-position="top-left" type="button">{{i18n:newtab.position_top_left}}</button><button class="preset-choice" data-clock-position="top-right" type="button">{{i18n:newtab.position_top_right}}</button><button class="preset-choice" data-clock-position="bottom-left" type="button">{{i18n:newtab.position_bottom_left}}</button><button class="preset-choice" data-clock-position="bottom-right" type="button">{{i18n:newtab.position_bottom_right}}</button></div>
          </section>
          <section class="category-panel" data-category-panel="cards" data-panel-title="{{i18n:newtab.cat_cards}}" hidden>
            <div class="settings-card">
              <div class="setting-row theme-switch-row"><div class="setting-copy"><span class="setting-title">{{i18n:newtab.widget_size}}</span></div><div class="preset-choice-grid choice-row-grid" id="widget-size" role="group" aria-label="{{i18n:newtab.widget_size}}"><button class="preset-choice" data-widget-size="compact" type="button">{{i18n:newtab.widget_size_compact}}</button><button class="preset-choice" data-widget-size="medium" type="button">{{i18n:newtab.widget_size_medium}}</button><button class="preset-choice" data-widget-size="large" type="button">{{i18n:newtab.widget_size_large}}</button></div></div>
              <div class="setting-row theme-switch-row"><div class="setting-copy"><span class="setting-title">{{i18n:newtab.widget_position}}</span></div><div class="preset-choice-grid choice-row-grid" id="widget-position" role="group" aria-label="{{i18n:newtab.widget_position}}"><button class="preset-choice" data-widget-position="bottom" type="button">{{i18n:newtab.widget_pos_bottom}}</button><button class="preset-choice" data-widget-position="left" type="button">{{i18n:newtab.widget_pos_left}}</button><button class="preset-choice" data-widget-position="right" type="button">{{i18n:newtab.widget_pos_right}}</button></div></div>
            </div>
            <h4 class="background-section-title">{{i18n:newtab.cat_cards}}</h4>
            <div class="settings-card">
              <input id="cards-toggle" type="checkbox" hidden aria-label="{{i18n:newtab.show_stat_cards}}">
              <div class="setting-row"><div class="setting-copy"><label class="setting-title" for="downloads-card-toggle">{{i18n:settings.appearance.show_downloads_card}}</label></div><div class="widget-order-btns"><button type="button" data-widget-move="downloads:up" aria-label="{{i18n:newtab.widget_move_up}}">↑</button><button type="button" data-widget-move="downloads:down" aria-label="{{i18n:newtab.widget_move_down}}">↓</button><label class="switch"><input id="downloads-card-toggle" type="checkbox" aria-label="{{i18n:settings.appearance.show_downloads_card}}"><span class="switch-track"></span></label></div></div>
              <div class="setting-row"><div class="setting-copy"><label class="setting-title" for="bookmarks-widget-toggle">{{i18n:newtab.widget_bookmarks}}</label></div><div class="widget-order-btns"><button type="button" data-widget-move="bookmarks:up" aria-label="{{i18n:newtab.widget_move_up}}">↑</button><button type="button" data-widget-move="bookmarks:down" aria-label="{{i18n:newtab.widget_move_down}}">↓</button><label class="switch"><input id="bookmarks-widget-toggle" type="checkbox" aria-label="{{i18n:newtab.widget_bookmarks}}"><span class="switch-track"></span></label></div></div>
              <div class="setting-row"><div class="setting-copy"><label class="setting-title" for="recent-widget-toggle">{{i18n:newtab.widget_recent}}</label></div><div class="widget-order-btns"><button type="button" id="recent-widget-clear-drawer" class="widget-clear-icon-btn" title="{{i18n:newtab.widget_recent_clear}}" aria-label="{{i18n:newtab.widget_recent_clear}}"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M20 4L13 11"/><path d="M10 8l6 6"/><path d="M10 8c-2.5 2-4.8 4.8-6 8l4 4c3.2-1.2 6-3.5 8-6"/><path d="M6.5 18.5l2-2"/></svg></button><button type="button" data-widget-move="recent:up" aria-label="{{i18n:newtab.widget_move_up}}">↑</button><button type="button" data-widget-move="recent:down" aria-label="{{i18n:newtab.widget_move_down}}">↓</button><label class="switch"><input id="recent-widget-toggle" type="checkbox" aria-label="{{i18n:newtab.widget_recent}}"><span class="switch-track"></span></label></div></div>
              <div class="setting-row"><div class="setting-copy"><label class="setting-title" for="sleeping-widget-toggle">{{i18n:newtab.widget_sleeping}}</label></div><div class="widget-order-btns"><button type="button" data-widget-move="sleeping:up" aria-label="{{i18n:newtab.widget_move_up}}">↑</button><button type="button" data-widget-move="sleeping:down" aria-label="{{i18n:newtab.widget_move_down}}">↓</button><label class="switch"><input id="sleeping-widget-toggle" type="checkbox" aria-label="{{i18n:newtab.widget_sleeping}}"><span class="switch-track"></span></label></div></div>
            </div>
          </section>
        </div>
      </div>
      <footer class="drawer-footer">
        <button class="drawer-reset-btn" id="newtab-reset-defaults" type="button"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M3 12a9 9 0 1 0 3-6.7L3 8"/><path d="M3 3v5h5"/></svg><span>{{i18n:newtab.reset_defaults}}</span></button>
        <button class="drawer-settings-btn" id="newtab-open-home-settings" type="button" title="{{i18n:newtab.manage_settings}}" aria-label="{{i18n:newtab.manage_settings}}"><img src="icons/settings.svg" alt=""><span>{{i18n:newtab.manage_settings}}</span></button>
      </footer>
    </div>
  </section>
</div>

<div class="shortcut-menu" id="shortcut-menu" role="menu" hidden data-options-label="{{i18n:newtab.shortcut_options}}" data-remove-label="{{i18n:newtab.remove_site}}" data-site-fallback="{{i18n:newtab.site_fallback}}" data-pin-label="{{i18n:newtab.pin_shortcut}}" data-unpin-label="{{i18n:newtab.unpin_shortcut}}"><button id="shortcut-menu-pin" type="button" role="menuitem">{{i18n:newtab.pin_shortcut}}</button><button id="shortcut-menu-move-left" type="button" role="menuitem">{{i18n:newtab.move_left}}</button><button id="shortcut-menu-move-right" type="button" role="menuitem">{{i18n:newtab.move_right}}</button><button id="shortcut-menu-edit" type="button" role="menuitem">{{i18n:newtab.edit_shortcut}}</button><button id="shortcut-menu-remove" type="button" role="menuitem">{{i18n:common.remove}}</button></div>
<div class="shortcut-dialog-overlay" id="shortcut-overlay" hidden><form class="shortcut-dialog" id="shortcut-form" role="dialog" aria-modal="true" aria-labelledby="shortcut-dialog-title"><h2 id="shortcut-dialog-title">{{i18n:newtab.add_shortcut}}</h2><label for="shortcut-name">{{i18n:newtab.shortcut_name}}</label><input id="shortcut-name" maxlength="180" autocomplete="off" required><label for="shortcut-url">URL</label><input id="shortcut-url" maxlength="2048" autocomplete="off" inputmode="url" required><p id="shortcut-error" class="shortcut-dialog-error" role="status"></p><div class="shortcut-dialog-actions"><button id="shortcut-cancel" type="button">{{i18n:common.cancel}}</button><button id="shortcut-save" type="submit" disabled>{{i18n:newtab.shortcut_done}}</button></div></form></div>
<main class="page" id="page"><section class="clock-widget" id="clock-widget"><div class="clock" id="clock"></div><div class="analog-clock" aria-hidden="true"><span class="clock-mark mark-12">12</span><span class="clock-mark mark-1">1</span><span class="clock-mark mark-2">2</span><span class="clock-mark mark-3">3</span><span class="clock-mark mark-4">4</span><span class="clock-mark mark-5">5</span><span class="clock-mark mark-6">6</span><span class="clock-mark mark-7">7</span><span class="clock-mark mark-8">8</span><span class="clock-mark mark-9">9</span><span class="clock-mark mark-10">10</span><span class="clock-mark mark-11">11</span><i class="clock-hand hour"></i><i class="clock-hand minute"></i><i class="clock-hand second"></i></div><div class="modern-analog-clock" aria-hidden="true"><span class="modern-tick tick-12"></span><span class="modern-tick tick-1"></span><span class="modern-tick tick-2"></span><span class="modern-tick tick-3"></span><span class="modern-tick tick-4"></span><span class="modern-tick tick-5"></span><span class="modern-tick tick-6"></span><span class="modern-tick tick-7"></span><span class="modern-tick tick-8"></span><span class="modern-tick tick-9"></span><span class="modern-tick tick-10"></span><span class="modern-tick tick-11"></span><i class="clock-hand modern-hour"></i><i class="clock-hand modern-minute"></i><i class="clock-hand modern-second"></i></div><div class="date" id="date"></div></section><div class="brand"><img src="dalinira-browser.png" alt="DaliNira Browser"></div><form class="search" id="search"><span class="search-icon"><img src="dalinira-browser.png" alt=""></span><input id="query" placeholder="__SEARCH_PLACEHOLDER__"><select id="engine" hidden><option__SELECTED_GOOGLE__>Google</option><option__SELECTED_DUCKDUCKGO__>DuckDuckGo</option><option__SELECTED_STARTPAGE__>Startpage</option><option__SELECTED_MOJEEK__>Mojeek</option></select><div class="engine-picker"><button id="engine-current" class="engine-current" type="button" aria-label="{{i18n:newtab.choose_engine}}"><span class="engine-logo"><img id="engine-current-icon" src="__GOOGLE_ENGINE_ICON__" alt="Google"></span></button><div class="engine-menu" id="engine-menu" hidden><button class="engine-option" data-engine="Google" type="button"><span class="engine-logo"><img src="__GOOGLE_ENGINE_ICON__" alt="Google"></span><span class="engine-option-label">Google</span></button><button class="engine-option" data-engine="DuckDuckGo" type="button"><span class="engine-logo"><img src="__DUCKDUCKGO_ENGINE_ICON__" alt="DuckDuckGo"></span><span class="engine-option-label">DuckDuckGo</span></button><button class="engine-option" data-engine="Startpage" type="button"><span class="engine-logo"><img src="__STARTPAGE_ENGINE_ICON__" alt="Startpage"></span><span class="engine-option-label">Startpage</span></button><button class="engine-option" data-engine="Mojeek" type="button"><span class="engine-logo"><img src="__MOJEEK_ENGINE_ICON__" alt="Mojeek"></span><span class="engine-option-label">Mojeek</span></button></div></div></form>)NTP");
  if (transport == NewTabTransport::Legacy) html += QStringLiteral(R"NTP(<iframe id="dalinira-suggest-bridge" style="display:none;" aria-hidden="true"></iframe><iframe id="dalinira-navigation-bridge" style="display:none;" aria-hidden="true"></iframe>)NTP");
  html += QString::fromUtf8(R"NTP(<section class="top-sites-strip" id="shortcuts" aria-label="{{i18n:newtab.frequent_sites}}"><div class="shortcuts" id="shortcut-list"></div></section><section class="cards" id="cards" aria-label="{{i18n:newtab.statistics}}" data-empty-label="{{i18n:newtab.widget_empty}}"><article id="downloads-card" data-widget-id="downloads" title="{{i18n:newtab.downloads_count_desc}}"><span class="card-icon" aria-hidden="true"><svg viewBox="0 0 24 24"><path d="M12 3v11m0 0 4-4m-4 4-4-4M5 19h14"/></svg></span><span class="card-copy"><b class="card-value" id="downloads-card-value">__DALINIRA_DOWNLOAD_COUNT__</b><small class="card-label">{{i18n:newtab.downloads}}</small><small class="card-detail">{{i18n:newtab.recent_items}}</small></span></article><article id="sleeping-widget" data-widget-id="sleeping" hidden><span class="card-icon" aria-hidden="true"><svg viewBox="0 0 24 24"><path d="M21 12.79A9 9 0 1 1 11.21 3a7 7 0 0 0 9.79 9.79Z"/></svg></span><span class="card-copy"><b class="card-value" id="sleeping-widget-value">0</b><small class="card-label">{{i18n:newtab.widget_sleeping}}</small><small class="card-detail">{{i18n:newtab.widget_sleeping_detail}}</small></span></article><article id="bookmarks-widget" class="widget-list-card" data-widget-id="bookmarks" hidden><div class="widget-header"><span class="card-icon" aria-hidden="true"><svg viewBox="0 0 24 24"><path d="M6 4h12v16l-6-4-6 4V4Z"/></svg></span><span class="card-copy"><small class="card-label">{{i18n:newtab.widget_bookmarks}}</small></span></div><ul class="widget-list" id="bookmarks-widget-list"></ul></article><article id="recent-widget" class="widget-list-card" data-widget-id="recent" hidden><div class="widget-header"><span class="card-icon" aria-hidden="true"><svg viewBox="0 0 24 24"><path d="M12 8v4l3 2m6-2a9 9 0 1 1-18 0 9 9 0 0 1 18 0Z"/></svg></span><span class="card-copy"><small class="card-label">{{i18n:newtab.widget_recent}}</small></span><button id="recent-widget-clear" class="widget-action-btn" type="button" title="{{i18n:newtab.widget_recent_clear}}" aria-label="{{i18n:newtab.widget_recent_clear}}"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M20 4L13 11"/><path d="M10 8l6 6"/><path d="M10 8c-2.5 2-4.8 4.8-6 8l4 4c3.2-1.2 6-3.5 8-6"/><path d="M6.5 18.5l2-2"/></svg></button></div><ul class="widget-list" id="recent-widget-list"></ul></article></section></main>
)NTP");
  if (transport == NewTabTransport::Legacy) html += QString::fromUtf8(R"NTP(<script>
const $=selector=>document.querySelector(selector);
const managedBackgroundCapability=__MANAGED_BACKGROUND_CAPABILITY__;
const searchPlaceholders=__SEARCH_PLACEHOLDERS__;
const engineIcons=__SEARCH_ENGINE_ICONS__;
function setEngine(value,notify=false){if(!engineIcons[value]||value==='Brave Search'||value==='Bing')value='Google';const select=$('#engine');const changed=select.value!==value;select.value=value;$('#query').placeholder=searchPlaceholders[value]||searchPlaceholders['Google'];document.querySelectorAll('input[name="custom-engine"]').forEach(input=>input.checked=input.value===value);const icon=$('#engine-current-icon');icon.src=engineIcons[value]||engineIcons['Google'];icon.alt=value;$('#engine-current').setAttribute('aria-label',{{i18n-js:newtab.engine_accessible}}.replace('%1',value));$('#engine-menu').hidden=true;if(notify&&changed){select.dispatchEvent(new Event('change',{bubbles:true}));location.href='dalinira://search-engine?engine='+encodeURIComponent(value)+'&cap='+encodeURIComponent(suggestionCapability)}}
window.daliniraSetSearchEngine=value=>{setEngine(value,false);if(window.daliniraSuggestionBridge&&document.activeElement===$('#query'))requestSuggestions()};
const defaults={theme:'plain',backgroundVisible:__BACKGROUND_VISIBLE_DEFAULT__,backgroundPreferenceSet:__BACKGROUND_PREF_SET_DEFAULT__,backgroundSource:__BACKGROUND_SOURCE_DEFAULT__,searchVisible:true,dim:0,clock:true,date:true,clockFormat:'auto',clockStyle:'wall',clockPosition:'auto',shortcuts:__SHORTCUTS_VISIBLE_DEFAULT__,topSitesSource:__TOP_SITES_SOURCE_DEFAULT__,hasNativeSource:__TOP_SITES_SOURCE_SET__,customShortcuts:__CUSTOM_SHORTCUTS_DEFAULT__,cards:false,showDownloadsCard:__SHOW_DOWNLOADS_CARD_DEFAULT__,frequentPanelOpacity:72,frequentIconOpacity:82,hiddenFrequentSites:[]};
const backgroundStyles={'solid-indigo':'linear-gradient(#2638b8,#2638b8)','solid-magenta':'linear-gradient(#a51d83,#a51d83)','solid-teal':'linear-gradient(#087f78,#087f78)','solid-ember':'linear-gradient(#a34420,#a34420)','gradient-violet':'linear-gradient(135deg,#251558,#7d2fe4 55%,#da3198)','gradient-aurora':'linear-gradient(135deg,#063d62,#087f78 55%,#69c67a)','gradient-ocean':'linear-gradient(135deg,#172a77,#176ca4 52%,#26b3c7)','gradient-sunset':'linear-gradient(135deg,#5b1838,#c44b43 52%,#f0a13b)'};
let stored={};try{stored=JSON.parse(localStorage.getItem('dalinira.newtab')||'{}')}catch{}
if(stored.cards!==undefined){if(stored.showDownloadsCard===undefined)stored.showDownloadsCard=stored.cards}
let p=Object.assign({},defaults,stored);if(defaults.backgroundPreferenceSet===true){p.backgroundVisible=defaults.backgroundVisible;p.backgroundPreferenceSet=true;p.backgroundSource=defaults.backgroundSource}else if(stored.backgroundPreferenceSet!==true)p.backgroundVisible=false;p.shortcuts=defaults.shortcuts;p.customShortcuts=defaults.customShortcuts;p.topSitesSource=defaults.hasNativeSource?defaults.topSitesSource:['frequent','bookmarks'].includes(stored.topSitesSource)?stored.topSitesSource:defaults.topSitesSource;if(!Array.isArray(p.hiddenFrequentSites))p.hiddenFrequentSites=[];const clamp=value=>Math.max(0,Math.min(100,Number(value)||0));const save=()=>{try{localStorage.setItem('dalinira.newtab',JSON.stringify(p))}catch(_){}};
window.daliniraFrequentSites=__DALINIRA_FREQUENT_SITES__;
window.daliniraFrequentSiteIcons=window.daliniraFrequentSiteIcons||{};
window.daliniraTopSiteSources={frequent:window.daliniraFrequentSites,bookmarks:__DALINIRA_BOOKMARKS__};
window.daliniraCardData=window.daliniraCardData||{downloads:__DALINIRA_DOWNLOAD_COUNT__};
function renderCardValues(){const dlEl=$('#downloads-card-value');if(dlEl)dlEl.textContent=String(window.daliniraCardData.downloads||0)}
window.daliniraSetDownloadCount=downloads=>{window.daliniraCardData.downloads=Math.max(0,Number(downloads)||0);renderCardValues()};
window.daliniraSetCardSettings=showDownloads=>{if(typeof showDownloads==='boolean')p.showDownloadsCard=showDownloads;p.cards=p.showDownloadsCard;save();render()};
function settingsChanged(){save();window.dispatchEvent(new Event('dalinira-frequent-settings-changed'))}
// DaliNira keeps each customization (the page's own storage is not available
// on every engine); it comes back in daliniraFrequentSiteConfig.
function persistSetting(key,value){const cap=(typeof suggestionCapability!=='undefined')?suggestionCapability:'';if(!cap)return;location.href='dalinira://newtab-settings?key='+encodeURIComponent(key)+'&value='+encodeURIComponent(String(value))+'&cap='+encodeURIComponent(cap)}
function frequentSitesCommand(op,url='',name='',original=''){let cmd='dalinira://frequent-sites?op='+encodeURIComponent(op);const cap=(typeof suggestionCapability!=='undefined')?suggestionCapability:'';if(cap)cmd+='&cap='+encodeURIComponent(cap);if(url)cmd+='&url='+encodeURIComponent(url);if(name)cmd+='&name='+encodeURIComponent(name);if(original)cmd+='&original='+encodeURIComponent(original);if(!cap||cmd.length>4096)return false;location.href=cmd;return true}
function getFrequentSiteKey(urlStr){if(!urlStr)return'';try{let s=String(urlStr).trim().toLowerCase();if(!s.includes('://'))s='https://'+s;const u=new URL(s);let host=u.hostname.toLowerCase();if(host.startsWith('www.'))host=host.slice(4);if(!host)return s;const port=u.port;if(port&&port!=='80'&&port!=='443')host+=':'+port;return host}catch(_){return String(urlStr).toLowerCase()}}
function removeFrequentSite(site){if(p.topSitesSource!=='frequent')return;const key=getFrequentSiteKey(site.url);if(key&&!p.hiddenFrequentSites.includes(key))p.hiddenFrequentSites.push(key);if(!p.hiddenFrequentSites.includes(site.url))p.hiddenFrequentSites.push(site.url);settingsChanged();render();frequentSitesCommand('hide',site.url)}
function removeBookmarkSite(site){if(p.topSitesSource!=='bookmarks')return;if(window.daliniraTopSiteSources&&Array.isArray(window.daliniraTopSiteSources.bookmarks)){window.daliniraTopSiteSources.bookmarks=window.daliniraTopSiteSources.bookmarks.filter(b=>b.url!==site.url)}render();frequentSitesCommand('remove-quick-access',site.url)}
let shortcutMenuAnchor=null;
function closeShortcutMenu(restoreFocus=false){const menu=$('#shortcut-menu');menu.hidden=true;if(shortcutMenuAnchor){shortcutMenuAnchor.setAttribute('aria-expanded','false');if(restoreFocus&&document.contains(shortcutMenuAnchor))shortcutMenuAnchor.focus()}shortcutMenuAnchor=null}
function showShortcutMenu(anchor,site,source){closeShortcutMenu();shortcutMenuAnchor=anchor;anchor.setAttribute('aria-expanded','true');const menu=$('#shortcut-menu');menu.hidden=false;const rect=anchor.getBoundingClientRect();menu.style.left=Math.max(8,Math.min(innerWidth-menu.offsetWidth-8,rect.right-menu.offsetWidth))+'px';menu.style.top=Math.max(8,Math.min(innerHeight-menu.offsetHeight-8,rect.bottom+4))+'px';$('#shortcut-menu-remove').setAttribute('aria-label',{{i18n-js:newtab.remove_site}}.replace('%1',site.name||{{i18n-js:newtab.site_fallback}}));$('#shortcut-menu-edit').onclick=()=>{closeShortcutMenu();openShortcutDialog(site,source)};$('#shortcut-menu-remove').onclick=()=>{closeShortcutMenu();if(source==='frequent')removeFrequentSite(site);else if(source==='custom'){if(frequentSitesCommand('remove-shortcut',site.url)){p.customShortcuts=p.customShortcuts.filter(entry=>entry.url!==site.url);settingsChanged();render()}}else removeBookmarkSite(site)};$('#shortcut-menu-edit').focus()}
document.addEventListener('pointerdown',event=>{if(!event.target.closest('#shortcut-menu,.shortcut-more'))closeShortcutMenu()});
// Right-click: a site tile opens its own menu (Shift keeps the browser's link
// menu); empty New Tab surfaces get no generic page menu (Back, Reload, Save
// As...). Text fields keep the browser's edit menu (undo, cut, copy, paste,
// select all); selected text and http(s) links keep the browser's menus.
function contextMenuTarget(event){const t=event.target;return t instanceof Element?t:t&&t.parentElement}
document.addEventListener('contextmenu',event=>{if(event.defaultPrevented)return;const target=contextMenuTarget(event);if(target){const field=target.closest('input,textarea');if(field)return;{if(String(getSelection()||'').trim())return;const link=target.closest('a[href]');if(link&&(link.protocol==='https:'||link.protocol==='http:')&&(!link.closest('.shortcut-wrap')||event.shiftKey))return}}event.preventDefault()});
window.addEventListener('resize',()=>closeShortcutMenu());window.addEventListener('scroll',()=>closeShortcutMenu(),true);
$('#shortcut-menu').addEventListener('keydown',event=>{if(event.key==='Escape'){event.preventDefault();event.stopPropagation();closeShortcutMenu(true)}else if(event.key==='ArrowDown'||event.key==='ArrowUp'){event.preventDefault();(document.activeElement===$('#shortcut-menu-edit')?$('#shortcut-menu-remove'):$('#shortcut-menu-edit')).focus()}else if(event.key==='Tab')closeShortcutMenu()});
function renderFrequentSites(){
  closeShortcutMenu();const strip=$('#shortcuts'),list=$('#shortcut-list');list.replaceChildren();
  const source=p.topSitesSource;
  const hiddenKeys=new Set((source==='frequent'?p.hiddenFrequentSites:[]).map(getFrequentSiteKey));
  const hiddenRaw=new Set(source==='frequent'?p.hiddenFrequentSites:[]);
  const sites=(source==='custom'?p.customShortcuts:(window.daliniraTopSiteSources[source]||[])).filter(site=>source!=='frequent'||(!hiddenKeys.has(getFrequentSiteKey(site.url))&&!hiddenRaw.has(site.url))).slice(0,source==='custom'?10:6);
  strip.hidden=!p.shortcuts;
  for(const site of sites){
    const wrap=document.createElement('div');wrap.className='shortcut-wrap';
    const button=document.createElement('a');button.className='shortcut';let siteHref='';
    try{const u=new URL(site.url);if(['https:','http:'].includes(u.protocol)&&!u.username&&!u.password){siteHref=u.href}}catch(_){}
    if(siteHref)button.href=siteHref;button.title=source==='frequent'?(site.title||site.name)+' · '+{{i18n-js:newtab.visits}}.replace('%1',site.visitCount):site.title||site.name;button.setAttribute('aria-label',button.title);
    const more=document.createElement('button');more.type='button';more.className='shortcut-more';const dots=document.createElementNS('http://www.w3.org/2000/svg','svg');dots.setAttribute('viewBox','0 0 24 24');dots.setAttribute('aria-hidden','true');for(const y of [6,12,18]){const dot=document.createElementNS('http://www.w3.org/2000/svg','circle');dot.setAttribute('cx','12');dot.setAttribute('cy',String(y));dot.setAttribute('r','1.5');dots.appendChild(dot)}more.appendChild(dots);more.title={{i18n-js:newtab.shortcut_options}};more.setAttribute('aria-label',more.title+' · '+site.name);more.setAttribute('aria-haspopup','menu');more.setAttribute('aria-expanded','false');more.onclick=event=>{event.preventDefault();event.stopPropagation();if(shortcutMenuAnchor===more)closeShortcutMenu(true);else showShortcutMenu(more,site,source)};
    const badge=document.createElement('span');badge.className='shortcut-icon';
    const cached=site.icon||(window.daliniraFrequentSiteIcons&&window.daliniraFrequentSiteIcons[site.url]);
    const sources=[cached].filter(Boolean);
    if(sources.length){const image=document.createElement('img');image.alt='';image.referrerPolicy='no-referrer';let next=0;const load=()=>{if(next<sources.length)image.src=sources[next++];else{image.remove();badge.textContent=(site.name||'?').charAt(0).toLocaleUpperCase(document.documentElement.lang||undefined)}};image.onerror=load;badge.appendChild(image);load()}else badge.textContent=(site.name||'?').charAt(0).toLocaleUpperCase(document.documentElement.lang||undefined);
    const label=document.createElement('span');label.className='shortcut-name';label.textContent=site.name;button.append(badge,label);wrap.append(button,more);wrap.addEventListener('contextmenu',event=>{if(event.shiftKey&&siteHref)return;event.preventDefault();if(shortcutMenuAnchor!==more)showShortcutMenu(more,site,source)});list.appendChild(wrap);
  }
  if(p.customShortcuts.length<10){const add=document.createElement('button');add.type='button';add.className='shortcut';add.id='add-shortcut';add.title={{i18n-js:newtab.add_shortcut}};const badge=document.createElement('span');badge.className='shortcut-icon';badge.textContent='+';badge.setAttribute('aria-hidden','true');const label=document.createElement('span');label.className='shortcut-name';label.textContent=add.title;add.append(badge,label);add.onclick=()=>openShortcutDialog();list.appendChild(add)}
  $('#customization-add-shortcut').disabled=p.customShortcuts.length>=10;
}
let shortcutPreviousFocus=null,shortcutOriginal='';
function closeShortcutDialog(){const dialog=$('#shortcut-overlay');if(dialog.hidden)return;dialog.hidden=true;document.body.classList.remove('shortcut-dialog-open');(shortcutPreviousFocus&&document.contains(shortcutPreviousFocus)?shortcutPreviousFocus:$('#customize')).focus()}
function openShortcutDialog(site=null,source='custom'){if(!site&&p.customShortcuts.length>=10)return;closeCustomization();closeSuggestions();shortcutPreviousFocus=document.activeElement;shortcutOriginal=site&&source==='custom'?site.url:'';$('#shortcut-form').reset();$('#shortcut-dialog-title').textContent=site?{{i18n-js:newtab.edit_shortcut}}:{{i18n-js:newtab.add_shortcut}};if(site){$('#shortcut-name').value=site.name;$('#shortcut-url').value=site.url}$('#shortcut-error').textContent='';$('#shortcut-overlay').hidden=false;document.body.classList.add('shortcut-dialog-open');validateShortcut();$('#shortcut-name').focus()}
function shortcutUrl(){const text=$('#shortcut-url').value.trim();if(!text||text.length>2048)return null;try{const u=new URL(text.includes('://')?text:'https://'+text);if(!['http:','https:'].includes(u.protocol)||!u.hostname||u.username||u.password)return null;return u.href}catch(_){return null}}
function validateShortcut(){const url=shortcutUrl();const name=$('#shortcut-name').value.trim();const duplicate=url&&p.customShortcuts.some(site=>site.url===url&&site.url!==shortcutOriginal);$('#shortcut-save').disabled=!name||!url||duplicate||(!shortcutOriginal&&p.customShortcuts.length>=10)||!suggestionCapability||('dalinira://frequent-sites?op='+(shortcutOriginal?'edit-shortcut':'add-shortcut')+'&original='+encodeURIComponent(shortcutOriginal)+'&cap='+encodeURIComponent(suggestionCapability)+'&url='+encodeURIComponent(url)+'&name='+encodeURIComponent(name)).length>4096;$('#shortcut-error').textContent=duplicate?{{i18n-js:newtab.shortcut_duplicate}}:$('#shortcut-url').value.trim()&&!url?{{i18n-js:newtab.shortcut_invalid_url}}:''}
$('#shortcut-name').oninput=validateShortcut;$('#shortcut-url').oninput=validateShortcut;
$('#shortcut-cancel').onclick=closeShortcutDialog;
$('#shortcut-form').onsubmit=event=>{event.preventDefault();validateShortcut();if($('#shortcut-save').disabled)return;const name=$('#shortcut-name').value.trim();const url=shortcutUrl();if(!frequentSitesCommand(shortcutOriginal?'edit-shortcut':'add-shortcut',url,name,shortcutOriginal))return;if(shortcutOriginal){p.customShortcuts=p.customShortcuts.map(site=>site.url===shortcutOriginal?{name,url}:site)}else p.customShortcuts.push({name,url});p.topSitesSource='custom';settingsChanged();closeShortcutDialog();render()};
$('#customization-add-shortcut').onclick=()=>openShortcutDialog();
$('#shortcut-overlay').addEventListener('pointerdown',event=>{if(event.target===$('#shortcut-overlay'))closeShortcutDialog()});
$('#shortcut-overlay').addEventListener('keydown',event=>{if(event.key==='Escape'){event.preventDefault();event.stopPropagation();closeShortcutDialog()}else if(event.key==='Tab'){const focusable=[...$('#shortcut-form').querySelectorAll('input,button:not(:disabled)')];const first=focusable[0],last=focusable.at(-1);if(event.shiftKey&&document.activeElement===first){event.preventDefault();last.focus()}else if(!event.shiftKey&&document.activeElement===last){event.preventDefault();first.focus()}}});
window.renderFrequentSites=renderFrequentSites;
function render(){p.frequentPanelOpacity=clamp(p.frequentPanelOpacity);p.frequentIconOpacity=clamp(p.frequentIconOpacity);if(p.backgroundSource!=='custom'&&!backgroundStyles[p.backgroundSource])p.backgroundSource='custom';if(!['auto','12','24'].includes(p.clockFormat))p.clockFormat='auto';if(!['classic','digital','minimal','wall','modern-analog','neon','flip'].includes(p.clockStyle))p.clockStyle='wall';if(!['auto','center','top-left','top-right','bottom-left','bottom-right'].includes(p.clockPosition))p.clockPosition='auto';if(!['frequent','bookmarks','custom'].includes(p.topSitesSource))p.topSitesSource='frequent';document.body.classList.toggle('plain',p.theme==='plain');document.body.classList.toggle('background-hidden',!p.backgroundVisible);const revision=encodeURIComponent(String(window.daliniraManagedBackgroundRevision||0));const managedQuery='?v='+revision+'&cap='+encodeURIComponent(managedBackgroundCapability);const background=p.backgroundSource==='custom'&&window.daliniraManagedBackgroundAvailable?"url('managed-background"+managedQuery+"')":backgroundStyles[p.backgroundSource]||'';document.documentElement.style.setProperty('--new-tab-background',background);document.documentElement.style.setProperty('--overlay',p.dim/100);document.documentElement.style.setProperty('--frequent-panel-alpha',p.frequentPanelOpacity/100);document.documentElement.style.setProperty('--frequent-icon-alpha',p.frequentIconOpacity/100);const clockPosition=p.clockPosition==='auto'?(p.backgroundVisible&&p.theme!=='plain'?'top-left':'center'):p.clockPosition;const clockWidget=$('#clock-widget');clockWidget.className='clock-widget style-'+p.clockStyle+' position-'+clockPosition;clockWidget.hidden=!p.clock;$('#date').hidden=!p.date;$('#search').hidden=!p.searchVisible;$('#shortcuts').hidden=!p.shortcuts;$('#downloads-card').hidden=!p.showDownloadsCard;$('#cards').hidden=!p.showDownloadsCard;$('#dim').value=p.dim;$('#dim-value').textContent=p.dim+'%';$('#clock-toggle').checked=p.clock;$('#date-toggle').checked=p.date;$('#background-toggle').checked=p.backgroundVisible;$('#search-toggle').checked=p.searchVisible;$('#shortcuts-toggle').checked=p.shortcuts;$('#downloads-card-toggle').checked=p.showDownloadsCard;if($('#cards-toggle'))$('#cards-toggle').checked=p.cards;document.querySelectorAll('[data-clock-format]').forEach(button=>{const active=button.dataset.clockFormat===p.clockFormat;button.classList.toggle('active',active);button.setAttribute('aria-pressed',String(active))});$('#frequent-panel-opacity').value=p.frequentPanelOpacity;$('#frequent-icon-opacity').value=p.frequentIconOpacity;$('#frequent-panel-value').textContent=p.frequentPanelOpacity+'%';$('#frequent-icon-value').textContent=p.frequentIconOpacity+'%';$('#restore-frequent-sites').disabled=!p.hiddenFrequentSites.length;$('#restore-frequent-sites').closest('.setting-row').hidden=p.topSitesSource!=='frequent';$('#suggestions-toggle').checked=window.daliniraSuggestionsEnabled===true;$('#custom-background-card').hidden=!window.daliniraManagedBackgroundAvailable;$('#background-remove').hidden=!window.daliniraManagedBackgroundAvailable;if(window.daliniraManagedBackgroundAvailable){const thumbnail=$('#custom-background-thumbnail');const source='managed-background-thumbnail'+managedQuery;if(thumbnail.getAttribute('src')!==source)thumbnail.setAttribute('src',source)}document.querySelectorAll('[data-background]').forEach(button=>{const selected=button.dataset.background===p.backgroundSource;button.classList.toggle('selected',selected);button.setAttribute('aria-pressed',String(selected))});document.querySelectorAll('input[name="top-sites-source"]').forEach(input=>input.checked=input.value===p.topSitesSource);document.querySelectorAll('[data-theme]').forEach(button=>{const active=button.dataset.theme===p.theme;button.classList.toggle('active',active);button.setAttribute('aria-pressed',String(active))});document.querySelectorAll('[data-clock-style]').forEach(button=>{const active=button.dataset.clockStyle===p.clockStyle;button.classList.toggle('active',active);button.setAttribute('aria-pressed',String(active))});document.querySelectorAll('[data-clock-position]').forEach(button=>{const active=button.dataset.clockPosition===p.clockPosition;button.classList.toggle('active',active);button.setAttribute('aria-pressed',String(active))});renderCardValues();renderFrequentSites();tick()}
window.render=render;
function applyFrequentConfig(){const config=window.daliniraFrequentSiteConfig;if(config&&typeof config==='object'){if(typeof config.visible==='boolean')p.shortcuts=config.visible;if(typeof config.panelOpacity==='number')p.frequentPanelOpacity=clamp(config.panelOpacity);if(typeof config.iconOpacity==='number')p.frequentIconOpacity=clamp(config.iconOpacity);if(Array.isArray(config.hiddenSites))p.hiddenFrequentSites=config.hiddenSites;if(typeof config.backgroundVisible==='boolean'){p.backgroundVisible=config.backgroundVisible;p.backgroundPreferenceSet=true}if(config.backgroundSource==='custom'||backgroundStyles[config.backgroundSource]){p.backgroundSource=config.backgroundSource;p.backgroundPreferenceSet=true}if(typeof config.searchVisible==='boolean')p.searchVisible=config.searchVisible;if(['frequent','bookmarks','custom'].includes(config.topSitesSource))p.topSitesSource=config.topSitesSource;if(Array.isArray(config.customShortcuts))p.customShortcuts=config.customShortcuts;if(['12','24','auto'].includes(config.clockFormat))p.clockFormat=config.clockFormat;if(['plain','flow'].includes(config.theme))p.theme=config.theme;if(['wall','modern-analog','classic','digital','minimal','neon','flip'].includes(config.clockStyle))p.clockStyle=config.clockStyle;if(['auto','center','top-left','top-right','bottom-left','bottom-right'].includes(config.clockPosition))p.clockPosition=config.clockPosition;if(typeof config.dim==='number')p.dim=Math.max(0,Math.min(80,config.dim));if(typeof config.clock==='boolean')p.clock=config.clock;if(typeof config.date==='boolean')p.date=config.date;if(typeof config.cards==='boolean')p.cards=config.cards;if(typeof config.showDownloadsCard==='boolean')p.showDownloadsCard=config.showDownloadsCard;if(typeof config.managedBackgroundAvailable==='boolean')window.daliniraManagedBackgroundAvailable=config.managedBackgroundAvailable;if(!window.daliniraManagedBackgroundAvailable&&p.backgroundSource==='custom')p.backgroundSource='custom';save()}render()}
window.applyFrequentConfig=applyFrequentConfig;
function tick(){const date=new Date();const browserLocale=document.documentElement.lang||(navigator.languages&&navigator.languages[0])||navigator.language||'';const locale=/^(c|posix)$/i.test(browserLocale)?undefined:browserLocale.replace('_','-');const options={hour:'numeric',minute:'2-digit'};if(p.clockFormat==='12')options.hour12=true;else if(p.clockFormat==='24')options.hour12=false;let timeStr='';try{timeStr=date.toLocaleTimeString(locale,options);$('#clock').textContent=timeStr;$('#date').textContent=date.toLocaleDateString(locale,{weekday:'long',day:'numeric',month:'long'})}catch(_){timeStr=date.toLocaleTimeString(undefined,options);$('#clock').textContent=timeStr;$('#date').textContent=date.toLocaleDateString(undefined,{weekday:'long',day:'numeric',month:'long'})}document.querySelectorAll('.preview-time').forEach(el=>el.textContent=timeStr);const seconds=date.getSeconds(),minutes=date.getMinutes()+seconds/60,hours=(date.getHours()%12)+minutes/60;const sDeg=seconds*6,mDeg=minutes*6,hDeg=hours*30;document.querySelectorAll('.clock-hand.second, .mini-second, .modern-second').forEach(el=>el.style.transform='translateX(-50%) rotate('+sDeg+'deg)');document.querySelectorAll('.clock-hand.minute, .mini-minute, .modern-minute').forEach(el=>el.style.transform='translateX(-50%) rotate('+mDeg+'deg)');document.querySelectorAll('.clock-hand.hour, .mini-hour, .modern-hour').forEach(el=>el.style.transform='translateX(-50%) rotate('+hDeg+'deg)')}
for(const [id,key] of [['clock-toggle','clock'],['date-toggle','date']])$('#'+id).onchange=event=>{p[key]=event.target.checked;settingsChanged();render();persistSetting(key,p[key])};
function syncCardSettings(){p.cards=p.showDownloadsCard;if($('#cards-toggle'))$('#cards-toggle').checked=p.cards;settingsChanged();render();const cap=(typeof suggestionCapability!=='undefined')?suggestionCapability:'';if(!cap)return;location.href='dalinira://card-settings?downloads='+(p.showDownloadsCard?'1':'0')+'&cap='+encodeURIComponent(cap)}
$('#downloads-card-toggle').onchange=event=>{p.showDownloadsCard=event.target.checked;syncCardSettings()};
const cardsToggleEl=$('#cards-toggle');if(cardsToggleEl){const toggleCards=event=>{p.cards=event.target.checked;p.showDownloadsCard=p.cards;syncCardSettings()};cardsToggleEl.onchange=toggleCards;cardsToggleEl.onclick=toggleCards}
function saveBackgroundPreference(withTheme=false){const cap=(typeof suggestionCapability!=='undefined')?suggestionCapability:'';if(!cap)return;location.href='dalinira://background-preference?source='+encodeURIComponent(p.backgroundSource)+'&visible='+(p.backgroundVisible?'1':'0')+(withTheme?'&theme='+encodeURIComponent(p.theme):'')+'&cap='+encodeURIComponent(cap)}
$('#background-toggle').onchange=event=>{p.backgroundVisible=event.target.checked;p.backgroundPreferenceSet=true;settingsChanged();render();saveBackgroundPreference()};
$('#search-toggle').onchange=event=>{p.searchVisible=event.target.checked;settingsChanged();render();persistSetting('searchVisible',p.searchVisible)};
$('#shortcuts-toggle').onchange=event=>{p.shortcuts=event.target.checked;settingsChanged();render();frequentSitesCommand('set-visible','',p.shortcuts?'1':'0')};
$('#dim').oninput=event=>{p.dim=+event.target.value;settingsChanged();render()};$('#dim').onchange=event=>{p.dim=+event.target.value;persistSetting('dim',p.dim)};
$('#frequent-panel-opacity').oninput=event=>{p.frequentPanelOpacity=+event.target.value;settingsChanged();render()};$('#frequent-panel-opacity').onchange=event=>{p.frequentPanelOpacity=+event.target.value;persistSetting('frequentPanelOpacity',p.frequentPanelOpacity)};
$('#frequent-icon-opacity').oninput=event=>{p.frequentIconOpacity=+event.target.value;settingsChanged();render()};$('#frequent-icon-opacity').onchange=event=>{p.frequentIconOpacity=+event.target.value;persistSetting('frequentIconOpacity',p.frequentIconOpacity)};
$('#restore-frequent-sites').onclick=()=>{p.hiddenFrequentSites=[];settingsChanged();render();frequentSitesCommand('restore')};
document.querySelectorAll('[data-theme]').forEach(button=>button.onclick=()=>{p.theme=button.dataset.theme;settingsChanged();render();persistSetting('theme',p.theme)});
document.querySelectorAll('[data-clock-style]').forEach(button=>button.onclick=()=>{p.clockStyle=button.dataset.clockStyle;settingsChanged();render();persistSetting('clockStyle',p.clockStyle)});
document.querySelectorAll('[data-clock-position]').forEach(button=>button.onclick=()=>{p.clockPosition=button.dataset.clockPosition;settingsChanged();render();persistSetting('clockPosition',p.clockPosition)});
document.querySelectorAll('input[name="custom-engine"]').forEach(input=>input.onchange=event=>setEngine(event.target.value,true));
document.querySelectorAll('input[name="top-sites-source"]').forEach(input=>input.onchange=event=>{p.topSitesSource=event.target.value;settingsChanged();render();frequentSitesCommand('set-source','',p.topSitesSource)});
document.querySelectorAll('[data-background]').forEach(button=>button.onclick=()=>{p.backgroundSource=button.dataset.background;p.backgroundVisible=true;p.backgroundPreferenceSet=true;p.theme='flow';settingsChanged();render();saveBackgroundPreference(true)});
document.querySelectorAll('[data-clock-format]').forEach(button=>button.onclick=()=>{p.clockFormat=button.dataset.clockFormat;settingsChanged();render();persistSetting('clockFormat',p.clockFormat)});
function backgroundCommand(op){if(!suggestionCapability)return false;location.href='dalinira://newtab-background?op='+encodeURIComponent(op)+'&cap='+encodeURIComponent(suggestionCapability);return true}
$('#background-upload').onclick=()=>{if(backgroundCommand('pick'))$('#background-status').textContent={{i18n-js:newtab.opening_file_picker}}};
$('#background-remove').onclick=()=>{backgroundCommand('remove')};
window.daliniraSetManagedBackgroundState=(available,revision)=>{window.daliniraManagedBackgroundAvailable=!!available;window.daliniraManagedBackgroundRevision=String(revision||0);if(!available&&p.backgroundSource==='custom')p.backgroundSource='builtin';save();render()};
window.daliniraBackgroundResult=(ok,message,available,revision,selectCustom)=>{window.daliniraManagedBackgroundAvailable=!!available;window.daliniraManagedBackgroundRevision=String(revision||0);const status=$('#background-status');status.textContent=message||'';status.classList.toggle('error',!ok);if(ok&&available&&selectCustom){p.backgroundSource='custom';p.backgroundVisible=true;p.backgroundPreferenceSet=true;p.theme='flow'}if(!available&&p.backgroundSource==='custom')p.backgroundSource='builtin';settingsChanged();render();saveBackgroundPreference()};
window.daliniraBackgroundCancelled=()=>{$('#background-status').textContent=''};
$('#suggestions-toggle').onchange=event=>{window.daliniraSuggestionsEnabled=event.target.checked;clearTimeout(suggestionRequestTimer);++suggestionId;closeSuggestions();if(!event.target.checked){suggestionRows=[];suggestionList.replaceChildren()}suggestionCommand('consent',{enabled:String(event.target.checked)});};

const overlay=$('#customization-overlay');const modal=$('#customization-modal');const categoryButtons=[...document.querySelectorAll('[data-category]')];let selectedCategory='background';let lastModalFocus=null;
const query=$('#query');const engineMenu=$('#engine-menu');
let suggestionCapability='',suggestionId=0,suggestionIndex=-1,suggestionRows=[],suggestionTypedValue='',suggestionPreviewActive=false,suggestionCommitPending=false;
window.navigationCapability='';
let suggestionBlurTimer=0,suggestionRequestTimer=0;
const suggestionList=document.createElement('div');suggestionList.className='suggestion-list';suggestionList.id='search-suggestions';suggestionList.setAttribute('role','listbox');suggestionList.hidden=true;$('#search').append(suggestionList);
query.setAttribute('role','combobox');query.setAttribute('aria-autocomplete','list');query.setAttribute('aria-controls','search-suggestions');query.setAttribute('aria-expanded','false');query.autocomplete='off';
function suggestionCommandUrl(op,params={}){if(!suggestionCapability)return'';return'dalinira://suggest?'+new URLSearchParams({op,cap:suggestionCapability,...params}).toString().replace(/\+/g,'%20')}
function suggestionCommand(op,params={}){const url=suggestionCommandUrl(op,params);if(!url)return;const bridge=$('#dalinira-suggest-bridge');if(bridge)bridge.src=url;else location.href=url}
function closeSuggestions(){suggestionList.hidden=true;query.setAttribute('aria-expanded','false');query.removeAttribute('aria-activedescendant');suggestionIndex=-1;}
function requestSuggestions(){clearTimeout(suggestionRequestTimer);suggestionCommitPending=false;suggestionPreviewActive=false;suggestionTypedValue=query.value;++suggestionId;if(window.daliniraSuggestionsEnabled!==true||!suggestionTypedValue.trim()){suggestionRows=[];suggestionList.replaceChildren();closeSuggestions();return}if(document.activeElement!==query)return;suggestionCommand('query',{q:suggestionTypedValue.slice(0,256),id:String(suggestionId)})}
function scheduleSuggestions(){clearTimeout(suggestionRequestTimer);suggestionCommitPending=false;suggestionPreviewActive=false;suggestionTypedValue=query.value;if(window.daliniraSuggestionsEnabled!==true||!suggestionTypedValue.trim()){suggestionRows=[];suggestionList.replaceChildren();closeSuggestions();return}suggestionRequestTimer=setTimeout(requestSuggestions,80)}
function selectSuggestion(index){if(suggestionCommitPending)return;const row=suggestionRows[index];if(!row)return;let url;try{url=new URL(row.url)}catch(_){return}if(!['https:','http:'].includes(url.protocol)||url.username||url.password)return;suggestionCommitPending=true;closeSuggestions();if(['search','remote','search-history'].includes(row.type)){const text=String(row.text||'').slice(0,256);query.value=text;query.setSelectionRange(text.length,text.length);suggestionCommand('activate',{q:text});return}location.href=url.href}
function highlightSuggestion(index,preview=false){suggestionIndex=index;Array.from(suggestionList.children).forEach((row,i)=>row.setAttribute('aria-selected',String(i===index)));if(index<0)return;query.setAttribute('aria-activedescendant','suggestion-'+index);suggestionList.children[index]?.scrollIntoView({block:'nearest'});if(!preview)return;const completion=String(suggestionRows[index]?.text||'').slice(0,256);if(completion.toLocaleLowerCase().startsWith(suggestionTypedValue.toLocaleLowerCase())){query.value=completion;query.setSelectionRange(suggestionTypedValue.length,completion.length);suggestionPreviewActive=true}}
window.daliniraSuggestionBridge=cap=>{suggestionCapability=cap;if(!defaults.hasNativeSource&&p.topSitesSource==='bookmarks'){defaults.hasNativeSource=true;frequentSitesCommand('set-source','',p.topSitesSource)}if(!$('#shortcut-overlay').hidden)validateShortcut();if(document.activeElement===query)requestSuggestions()};
window.daliniraSuggestionConsent=(enabled,allowed=true)=>{window.daliniraSuggestionsEnabled=enabled===true;$('#suggestions-toggle').disabled=!allowed;render();clearTimeout(suggestionRequestTimer);++suggestionId;closeSuggestions();if(!window.daliniraSuggestionsEnabled){suggestionRows=[];suggestionList.replaceChildren();return}if(document.activeElement===query)requestSuggestions()};
window.daliniraShowSuggestions=(id,text,rows)=>{
 if(id!==suggestionId||text!==query.value||document.activeElement!==query||!Array.isArray(rows))return;
 suggestionRows=rows.slice(0,12);suggestionList.replaceChildren();suggestionIndex=-1;
 suggestionTypedValue=text;suggestionPreviewActive=false;suggestionCommitPending=false;suggestionRows.forEach((row,index)=>{const item=document.createElement('div');item.className='suggestion-row';item.id='suggestion-'+index;item.setAttribute('role','option');item.setAttribute('aria-selected','false');const button=document.createElement('a');button.className='suggestion-action';button.href=suggestionCommandUrl('activate',{q:String(row.text||'').slice(0,256)});const activate=()=>selectSuggestion(index);button.onpointerdown=event=>{if(event.button!==0)return;event.preventDefault();event.stopPropagation();activate()};button.onclick=event=>{event.preventDefault();event.stopPropagation();activate()};
 const icon=document.createElement('img');icon.alt='';icon.src=engineIcons[$('#engine').value];
 if(!['remote','search','search-history'].includes(row.type)&&typeof row.icon==='string'&&row.icon.startsWith('dalinira://newtab/favicon?')){icon.src=row.icon;icon.onerror=()=>{icon.onerror=null;icon.src=engineIcons[$('#engine').value]};}
 const label=document.createElement('span');label.textContent=String(row.text||'');button.append(icon,label);item.onmouseenter=()=>highlightSuggestion(index);item.append(button);if(row.removable===true){const remove=document.createElement('a');remove.className='suggestion-remove';remove.title={{i18n-js:newtab.delete_search_history_item}};remove.setAttribute('aria-label',remove.title);remove.href=suggestionCommandUrl('delete-suggestion',{type:row.type,url:row.url,q:String(row.text||'').slice(0,256),input:text.slice(0,256),id:String(suggestionId)});let removalPending=false;const removeHistory=()=>{if(removalPending)return;removalPending=true;query.value=text;suggestionPreviewActive=false;++suggestionId;suggestionCommand('delete-suggestion',{type:row.type,url:row.url,q:String(row.text||'').slice(0,256),input:text.slice(0,256),id:String(suggestionId)});window.daliniraShowSuggestions(suggestionId,text,suggestionRows.filter(candidate=>candidate!==row))};remove.onpointerdown=event=>{if(event.button!==0)return;event.preventDefault();event.stopPropagation();removeHistory()};remove.onclick=event=>{event.preventDefault();event.stopPropagation();removeHistory()};remove.innerHTML='<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M6 6l12 12M18 6L6 18"/></svg>';item.append(remove)}suggestionList.append(item)});
 suggestionList.hidden=!suggestionRows.length;query.setAttribute('aria-expanded',String(!!suggestionRows.length));
};
query.addEventListener('input',scheduleSuggestions);query.addEventListener('focus',()=>{clearTimeout(suggestionBlurTimer);requestSuggestions()});query.addEventListener('blur',()=>{clearTimeout(suggestionRequestTimer);clearTimeout(suggestionBlurTimer);suggestionBlurTimer=setTimeout(()=>{if(document.activeElement!==query&&!suggestionList.matches(':hover'))closeSuggestions()},250)});suggestionList.addEventListener('mousedown',()=>clearTimeout(suggestionBlurTimer));
query.addEventListener('keydown',event=>{if(event.key==='Escape'){if(suggestionPreviewActive){query.value=suggestionTypedValue;query.setSelectionRange(query.value.length,query.value.length)}++suggestionId;closeSuggestions();return}if(suggestionList.hidden)return;if(event.key==='ArrowDown'||event.key==='ArrowUp'){event.preventDefault();const delta=event.key==='ArrowDown'?1:-1;highlightSuggestion((suggestionIndex+delta+suggestionRows.length)%suggestionRows.length,true)}else if(event.key==='Enter'&&suggestionIndex>=0){event.preventDefault();selectSuggestion(suggestionIndex)}});
$('#engine').addEventListener('change',()=>{clearTimeout(suggestionRequestTimer);++suggestionId;closeSuggestions()});

function updateSearchMode(){const pickerActive=!!document.activeElement.closest?.('.engine-picker');const active=document.activeElement===query||pickerActive||!engineMenu.hidden||query.value.length>0;$('#page').classList.toggle('search-focused',active)}
query.addEventListener('focus',()=>$('#page').classList.add('search-focused'));query.addEventListener('input',updateSearchMode);query.addEventListener('blur',()=>setTimeout(updateSearchMode,0));
function selectCategory(category,focus=false){if(!categoryButtons.some(button=>button.dataset.category===category))category='background';selectedCategory=category;categoryButtons.forEach(button=>{const selected=button.dataset.category===category;button.setAttribute('aria-selected',String(selected));if(selected&&focus)button.focus()});document.querySelectorAll('[data-category-panel]').forEach(panel=>panel.hidden=panel.dataset.categoryPanel!==category)}
function openCustomization(category=selectedCategory){lastModalFocus=document.activeElement;document.body.classList.add('customization-open');overlay.hidden=false;$('#customize').setAttribute('aria-expanded','true');selectCategory(category);requestAnimationFrame(()=>categoryButtons.find(button=>button.dataset.category===selectedCategory).focus())}
function closeCustomization(){if(overlay.hidden)return;document.body.classList.remove('customization-open');overlay.hidden=true;$('#customize').setAttribute('aria-expanded','false');(lastModalFocus&&document.contains(lastModalFocus)?lastModalFocus:$('#customize')).focus()}
categoryButtons.forEach(button=>button.onclick=()=>selectCategory(button.dataset.category,true));
$('#customization-close').onclick=closeCustomization;
$('#customize').onclick=()=>overlay.hidden?openCustomization():closeCustomization();
overlay.addEventListener('pointerdown',event=>{if(event.target===overlay)closeCustomization()});
document.addEventListener('keydown',event=>{if(event.key==='Escape'){if(!overlay.hidden){event.preventDefault();closeCustomization()}else{engineMenu.hidden=true;if(!query.value){query.blur();document.activeElement.blur?.()}updateSearchMode()}return}if(event.key!=='Tab'||overlay.hidden)return;const focusable=[...modal.querySelectorAll('button:not(:disabled),input:not(:disabled),select:not(:disabled),[tabindex]:not([tabindex="-1"])')].filter(item=>!item.closest('[hidden]'));if(!focusable.length)return;const first=focusable[0],last=focusable.at(-1);if(event.shiftKey&&document.activeElement===first){event.preventDefault();last.focus()}else if(!event.shiftKey&&document.activeElement===last){event.preventDefault();first.focus()}});
window.daliniraCustomization={open:openCustomization,close:closeCustomization,select:selectCategory,isOpen:()=>!overlay.hidden,category:()=>selectedCategory};
document.documentElement.dataset.customizationReady='true';

$('#search').onsubmit=event=>{event.preventDefault();const value=$('#query').value.trim();if(!value||!window.navigationCapability)return;clearTimeout(suggestionRequestTimer);++suggestionId;closeSuggestions();const engine=$('#engine').value||'Google';const bridge=$('#dalinira-navigation-bridge');bridge.src='dalinira://navigate?q='+encodeURIComponent(value)+'&engine='+encodeURIComponent(engine)+'&cap='+encodeURIComponent(window.navigationCapability);};
$('#engine-current').onclick=event=>{event.preventDefault();engineMenu.hidden=!engineMenu.hidden;updateSearchMode()};
document.querySelectorAll('.engine-option').forEach(button=>button.onclick=()=>{setEngine(button.dataset.engine,true);query.focus();updateSearchMode()});
document.addEventListener('pointerdown',event=>{if(!event.target.closest('.engine-picker')){engineMenu.hidden=true;setTimeout(updateSearchMode,0)}});
window.addEventListener('dalinira-frequent-sites',applyFrequentConfig);
window.addEventListener('dalinira-frequent-site-icons',renderFrequentSites);
window.addEventListener('dalinira-settings-search-suggestions',render);
setEngine($('#engine').value);applyFrequentConfig();tick();setInterval(tick,1000);
</script>)NTP");
  html += QStringLiteral("\n</body>\n</html>");
  // Named tokens, not QString::arg(): arg() also rewrote the page script's own
  // '%1' placeholders (e.g. "%1 search engine" became "DuckDuckGo%1 search engine").
  html.replace(QStringLiteral("__THEME_MODE__"),
               dalinira::layout::applicationUsesLightTheme() ? QStringLiteral("light") : QStringLiteral("dark"));
  html.replace(QStringLiteral("__SELECTED_GOOGLE__"), google);
  html.replace(QStringLiteral("__SELECTED_DUCKDUCKGO__"), duck);
  html.replace(QStringLiteral("__SELECTED_STARTPAGE__"), startpage);
  html.replace(QStringLiteral("__SELECTED_MOJEEK__"), mojeek);
  // Localize the static template before any page/user data is injected. The
  // language code also drives the clock/date locale inside the page.
  html = I18n::localizeHtml(html);
  QString effectiveDefault = defaultEngine;
  if (transport == NewTabTransport::Legacy &&
      (effectiveDefault == QLatin1String("Brave Search") || effectiveDefault == QLatin1String("Bing"))) {
    effectiveDefault = QStringLiteral("Google");
  }
  const bool customDefault = effectiveDefault != QLatin1String("Google")
      && effectiveDefault != QLatin1String("DuckDuckGo")
      && effectiveDefault != QLatin1String("Startpage")
      && effectiveDefault != QLatin1String("Mojeek");
  if (customDefault) {
    const QString escaped = effectiveDefault.toHtmlEscaped();
    html.replace(QStringLiteral("<select id=\"engine\" hidden>"),
                 QStringLiteral("<select id=\"engine\" hidden><option selected>%1</option>").arg(escaped));
    html.replace(QStringLiteral("<div class=\"engine-menu\" id=\"engine-menu\" hidden>"),
                 QStringLiteral("<div class=\"engine-menu\" id=\"engine-menu\" hidden><button class=\"engine-option\" data-engine=\"%1\" type=\"button\"><span class=\"engine-logo\"><img src=\"duckduckgo.ico\" alt=\"%1\"></span><span class=\"engine-option-label\">%1</span></button>").arg(escaped));
  }
  html.replace(QLatin1String("__SEARCH_PLACEHOLDER__"), localizedSearchPlaceholder(effectiveDefault).toHtmlEscaped());
  QStringList placeholders;
  QStringList engineIcons;
  for (const auto &definition : dalinira::core::searchEngineDefinitions()) {
    const QString engine = QString::fromLatin1(definition.id);
    const QString iconAsset = QString::fromLatin1(definition.iconAsset);
    placeholders.append(jsonStringLiteral(engine) + QLatin1Char(':') + jsonStringLiteral(localizedSearchPlaceholder(engine)));
    engineIcons.append(jsonStringLiteral(engine) + QLatin1Char(':') + jsonStringLiteral(iconAsset));
    QString token = engine.toUpper();
    token.replace(QLatin1Char(' '), QLatin1Char('_'));
    html.replace(QStringLiteral("__%1_ENGINE_ICON__").arg(token), iconAsset.toHtmlEscaped());
  }
  if (customDefault) {
    placeholders.append(jsonStringLiteral(effectiveDefault) + QLatin1Char(':')
                        + jsonStringLiteral(localizedSearchPlaceholder(effectiveDefault)));
    engineIcons.append(jsonStringLiteral(effectiveDefault) + QLatin1Char(':')
                       + jsonStringLiteral(QStringLiteral("duckduckgo.ico")));
  }
  QString placeholderJson = QLatin1Char('{') + placeholders.join(QLatin1Char(',')) + QLatin1Char('}');
  placeholderJson.replace(QLatin1String("</"), QLatin1String("<\\/"));
  html.replace(QLatin1String("__SEARCH_PLACEHOLDERS__"), placeholderJson);
  html.replace(QLatin1String("__SEARCH_ENGINE_ICONS__"),
               QLatin1Char('{') + engineIcons.join(QLatin1Char(',')) + QLatin1Char('}'));
  html.replace(QLatin1String("__DALINIRA_FREQUENT_SITES__"), freqJson);
  html.replace(QLatin1String("__DALINIRA_BOOKMARKS__"), bkmkJson);
  html.replace(QLatin1String("__DALINIRA_DOWNLOAD_COUNT__"),
               QString::number(std::max(0, recentDownloadCount)));
  html.replace(QLatin1String("__SHOW_DOWNLOADS_CARD_DEFAULT__"),
               showDownloadsCard ? QStringLiteral("true") : QStringLiteral("false"));
  const bool backgroundPreferenceSet = dalinira::ui_profile::getVisualValue(
      QStringLiteral("browser/backgroundPreferenceSet"), false).toBool();
  const bool backgroundVisible = dalinira::ui_profile::getVisualValue(
      QStringLiteral("browser/backgroundVisible"), false).toBool();
  QString backgroundSource = dalinira::ui_profile::getVisualValue(
      QStringLiteral("browser/backgroundSource"), QStringLiteral("builtin")).toString();
  static const QStringList allowedBackgroundSources{
      QStringLiteral("builtin"), QStringLiteral("custom"), QStringLiteral("solid-indigo"),
      QStringLiteral("solid-magenta"), QStringLiteral("solid-teal"), QStringLiteral("solid-ember"),
      QStringLiteral("gradient-violet"), QStringLiteral("gradient-aurora"),
      QStringLiteral("gradient-ocean"), QStringLiteral("gradient-sunset")};
  if (!allowedBackgroundSources.contains(backgroundSource)) backgroundSource = QStringLiteral("builtin");
  html.replace(QLatin1String("__SHORTCUTS_VISIBLE_DEFAULT__"), dalinira::ui_profile::getVisualValue(QStringLiteral("browser/showFrequentSites"), true).toBool() ? QStringLiteral("true") : QStringLiteral("false"));
  html.replace(QLatin1String("__TOP_SITES_SOURCE_SET__"), dalinira::ui_profile::getVisualValue(QStringLiteral("browser/topSitesSource")).isValid() ? QStringLiteral("true") : QStringLiteral("false"));
  html.replace(QLatin1String("__TOP_SITES_SOURCE_DEFAULT__"), jsonStringLiteral(dalinira::newtab::shortcuts::source()));
  html.replace(QLatin1String("__BACKGROUND_VISIBLE_DEFAULT__"),
               backgroundVisible ? QStringLiteral("true") : QStringLiteral("false"));
  html.replace(QLatin1String("__BACKGROUND_PREF_SET_DEFAULT__"),
               backgroundPreferenceSet ? QStringLiteral("true") : QStringLiteral("false"));
  html.replace(QLatin1String("__BACKGROUND_SOURCE_DEFAULT__"), jsonStringLiteral(backgroundSource));
  html.replace(QLatin1String("__MANAGED_BACKGROUND_CAPABILITY__"),
               jsonStringLiteral(managedBackgroundCapability));
  // Insert user labels last so template-looking text stays literal.
  html.replace(QLatin1String("__CUSTOM_SHORTCUTS_DEFAULT__"), jsonForInlineScript(dalinira::newtab::shortcuts::load()));
  return html;
}

QString newTabTopSitesUpdateScript(const QJsonArray &frequentSites,
                                   const QJsonArray &bookmarks) {
  return QStringLiteral(
      "(()=>{const frequent=%1;const bookmarks=%2;"
      "window.daliniraFrequentSites=frequent;"
      "window.daliniraTopSiteSources={frequent,bookmarks};"
      "if(typeof window.renderFrequentSites==='function')window.renderFrequentSites();})()")
      .arg(jsonForInlineScript(frequentSites), jsonForInlineScript(bookmarks));
}

QString newTabDownloadCountScript(int count) {
  return QStringLiteral("if(window.daliniraSetDownloadCount)window.daliniraSetDownloadCount(%1);")
      .arg(std::max(0, count));
}

QString newTabCardSettingsUpdateScript(bool showDownloadsCard) {
  return QStringLiteral("if(window.daliniraSetCardSettings)window.daliniraSetCardSettings(%1);")
      .arg(showDownloadsCard ? QStringLiteral("true") : QStringLiteral("false"));
}

NewTabCardSettings storedNewTabCardSettings() {
  const bool legacy = dalinira::ui_profile::getVisualValue(QStringLiteral("browser/cards"), true).toBool();
  return {dalinira::ui_profile::getVisualValue(QStringLiteral("browser/showDownloadsCard"), legacy).toBool()};
}

void storeNewTabCardSettings(const NewTabCardSettings &settings) {
  dalinira::ui_profile::setVisualValue(QStringLiteral("browser/showDownloadsCard"), settings.showDownloads);
  dalinira::ui_profile::setVisualValue(QStringLiteral("browser/cards"), settings.showDownloads);
}

namespace {
struct NewTabVisualRule {
  const char *key;
  const char *storage;
  int minimum, maximum;              // numbers
  QStringList choices;               // strings; empty for numbers and booleans
  bool boolean;
};
const QList<NewTabVisualRule> &newTabVisualRules() {
  static const QList<NewTabVisualRule> rules{
      {"frequentPanelOpacity", "browser/frequentSitesPanelOpacity", 0, 100, {}, false},
      {"frequentIconOpacity", "browser/frequentSitesIconOpacity", 0, 100, {}, false},
      {"dim", "browser/newTab/dim", 0, 80, {}, false},
      {"theme", "browser/newTab/theme", 0, 0, {QStringLiteral("plain"), QStringLiteral("flow")}, false},
      {"clock", "browser/newTab/clock", 0, 0, {}, true},
      {"date", "browser/newTab/date", 0, 0, {}, true},
      {"searchVisible", "browser/newTab/searchVisible", 0, 0, {}, true},
      {"clockFormat", "browser/newTab/clockFormat", 0, 0, {QStringLiteral("auto"), QStringLiteral("12"), QStringLiteral("24")}, false},
      {"clockStyle", "browser/newTab/clockStyle", 0, 0,
       {QStringLiteral("wall"), QStringLiteral("modern-analog"), QStringLiteral("classic"), QStringLiteral("digital"),
        QStringLiteral("minimal"), QStringLiteral("neon"), QStringLiteral("flip")}, false},
      {"clockPosition", "browser/newTab/clockPosition", 0, 0,
       {QStringLiteral("auto"), QStringLiteral("center"), QStringLiteral("top-left"), QStringLiteral("top-right"),
        QStringLiteral("bottom-left"), QStringLiteral("bottom-right")}, false}};
  return rules;
}

// The rule's typed value of `text` (a stored INI string or a page's query
// value); invalid when it is not one of the rule's values.
QJsonValue newTabVisualValue(const NewTabVisualRule &rule, const QString &text) {
  if (rule.boolean) {
    if (text == QLatin1String("true") || text == QLatin1String("1")) return true;
    if (text == QLatin1String("false") || text == QLatin1String("0")) return false;
    return QJsonValue::Undefined;
  }
  if (!rule.choices.isEmpty()) return rule.choices.contains(text) ? QJsonValue(text) : QJsonValue::Undefined;
  bool ok = false;
  const int number = text.toInt(&ok);
  return ok && number >= rule.minimum && number <= rule.maximum ? QJsonValue(number) : QJsonValue::Undefined;
}
}  // namespace

bool storeNewTabVisualSetting(const QString &key, const QString &value) {
  for (const auto &rule : newTabVisualRules()) {
    if (key != QLatin1String(rule.key)) continue;
    const QJsonValue typed = newTabVisualValue(rule, value);
    if (typed.isUndefined()) return false;
    dalinira::ui_profile::setVisualValue(QLatin1String(rule.storage), typed.toVariant());
    return true;
  }
  return false;
}

QJsonObject storedNewTabVisualSettings() {
  QJsonObject values;
  for (const auto &rule : newTabVisualRules()) {
    if (QLatin1String(rule.key).startsWith(QLatin1String("frequent"))) continue;
    const QVariant stored = dalinira::ui_profile::getVisualValue(QLatin1String(rule.storage));
    if (!stored.isValid()) continue;
    const QJsonValue typed = newTabVisualValue(rule, stored.toString());
    if (!typed.isUndefined()) values.insert(QLatin1String(rule.key), typed);
  }
  return values;
}

QString newTabBackgroundStateUpdateScript(bool available, quint64 revision) {
  return QStringLiteral("if(window.daliniraSetManagedBackgroundState)window.daliniraSetManagedBackgroundState(%1,%2);")
      .arg(available ? QStringLiteral("true") : QStringLiteral("false"))
      .arg(revision);
}

QString newTabBackgroundResultScript(bool ok, const QString &message,
                                     bool available, quint64 revision,
                                     bool selectCustom) {
  return QStringLiteral("if(window.daliniraBackgroundResult)window.daliniraBackgroundResult(%1,%2,%3,%4,%5);")
      .arg(ok ? QStringLiteral("true") : QStringLiteral("false"),
           jsonStringLiteral(message),
           available ? QStringLiteral("true") : QStringLiteral("false"),
           QString::number(revision),
           selectCustom ? QStringLiteral("true") : QStringLiteral("false"));
}

QString adultBlockedWarningHtml() {
  return I18n::localizeHtml(QString::fromUtf8(R"ABW(<!doctype html>
<html lang="{{i18n-lang}}" dir="ltr">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'">
<title>{{i18n:blockpage.adult_title}}</title>
<style>
:root { color-scheme: dark; font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, Ubuntu, sans-serif; }
* { box-sizing: border-box; }
body { margin: 0; min-height: 100vh; background: #0c1017; color: #e4ebf5; display: grid; place-items: center; padding: 24px; }
.card { background: #151b24; border: 1.5px solid #3c1e24; border-radius: 16px; padding: 36px 32px; max-width: 560px; width: 100%; box-shadow: 0 12px 36px rgba(0,0,0,0.6); text-align: center; }
.icon-box { width: 68px; height: 68px; margin: 0 auto 20px; border-radius: 50%; background: #2b181e; border: 2px solid #e04856; display: grid; place-items: center; font-size: 32px; }
h1 { font-size: 22px; font-weight: 700; margin: 0 0 12px; color: #ff6b6b; }
.main-msg { font-size: 16px; font-weight: 600; color: #f0f4f8; margin: 0 0 16px; }
p.desc { font-size: 14px; color: #9aa7b8; line-height: 1.6; margin: 0 0 28px; }
.actions { display: flex; gap: 12px; justify-content: center; flex-wrap: wrap; }
button { border: 0; border-radius: 8px; padding: 10px 24px; font-size: 14px; font-weight: 600; cursor: pointer; transition: all .16s; }
.btn-back { background: #2367d1; color: #ffffff; }
.btn-back:hover { background: #2f79ec; }
</style>
</head>
<body>
<div class="card">
  <div class="icon-box">🛡️</div>
  <h1>{{i18n:blockpage.adult_heading}}</h1>
  <div class="main-msg">{{i18n:blockpage.adult_main}}</div>
  <p class="desc">{{i18n-html:blockpage.adult_body_html}}</p>
  <div class="actions">
    <button class="btn-back" onclick="goBack()">{{i18n:blockpage.go_back}}</button>
  </div>
</div>
<script>
function goBack() {
  if (window.history.length > 1) {
    window.history.back();
  } else {
    window.location.href = 'dalinira://newtab';
  }
}
</script>
</body>
</html>)ABW"));
}

QString incognitoNewTabHtml(const QString &defaultEngine) {
  QString normalizedEngine = defaultEngine;
  if (normalizedEngine == QLatin1String("Brave Search") || normalizedEngine == QLatin1String("Bing")) {
    normalizedEngine = QStringLiteral("Google");
  }
  const QString engine = (normalizedEngine == QLatin1String("Google") ||
                          normalizedEngine == QLatin1String("DuckDuckGo") ||
                          normalizedEngine == QLatin1String("Startpage") ||
                          normalizedEngine == QLatin1String("Mojeek"))
                             ? normalizedEngine
                             : QStringLiteral("DuckDuckGo");
  const QString placeholder = I18n::text(QStringLiteral("newtab.search_private_placeholder")).arg(engine);

  return I18n::localizeHtml(QString::fromUtf8(R"INCOGNITO(<!doctype html>
<html lang="{{i18n-lang}}" dir="ltr">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>{{i18n:tab.new_private}}</title>
<style>
:root {
  color-scheme: dark;
  --bg-dark: #090e15;
  --card-bg: rgba(18, 25, 36, 0.78);
  --card-border: rgba(255, 255, 255, 0.08);
  --accent-cyan: #38bdf8;
  --accent-glow: rgba(56, 189, 248, 0.18);
  --text-main: #f1f5f9;
  --text-muted: #94a3b8;
}
* { box-sizing: border-box; }
body {
  margin: 0;
  min-height: 100vh;
  background-color: var(--bg-dark);
  background: radial-gradient(ellipse 900px 520px at 50% 120px, rgba(24, 38, 58, 0.55) 0%, var(--bg-dark) 85%);
  color: var(--text-main);
  font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Oxygen, Ubuntu, Cantarell, sans-serif;
  display: flex;
  flex-direction: column;
  align-items: center;
  justify-content: center;
  padding: 40px 20px;
}
.container {
  width: min(740px, 100%);
  text-align: center;
  animation: fadeIn 0.35s ease-out;
}
@keyframes fadeIn {
  from { opacity: 0; transform: translateY(8px); }
  to { opacity: 1; transform: translateY(0); }
}
.badge-wrap {
  width: 96px;
  height: 96px;
  border-radius: 50%;
  background: linear-gradient(145deg, #182332, #101722);
  border: 2px solid rgba(56, 189, 248, 0.3);
  box-shadow: 0 16px 36px rgba(0, 0, 0, 0.55), 0 0 30px var(--accent-glow);
  display: grid;
  place-items: center;
  margin: 0 auto 22px;
}
.badge-wrap svg {
  width: 52px;
  height: 52px;
  stroke: #f8fafc;
}
h1 {
  font-size: 28px;
  font-weight: 700;
  margin: 0 0 10px;
  letter-spacing: -0.02em;
  color: #ffffff;
}
.intro {
  font-size: 14.5px;
  line-height: 1.6;
  color: var(--text-muted);
  max-width: 620px;
  margin: 0 auto 28px;
}
.search-bar {
  position: relative;
  display: flex;
  align-items: center;
  width: min(580px, 100%);
  height: 50px;
  margin: 0 auto 34px;
  border: 1.5px solid rgba(56, 189, 248, 0.45);
  border-radius: 26px;
  background: rgba(13, 19, 29, 0.9);
  padding: 0 16px;
  box-shadow: 0 8px 25px rgba(0,0,0,0.45);
  transition: border-color 0.2s, box-shadow 0.2s, transform 0.2s;
}
.search-bar:focus-within {
  border-color: #38bdf8;
  box-shadow: 0 10px 30px rgba(0,0,0,0.55), 0 0 20px var(--accent-glow);
  transform: translateY(-1px);
}
.search-icon {
  width: 20px;
  height: 20px;
  margin-right: 12px;
  opacity: 0.75;
}
.search-input {
  flex: 1;
  background: transparent;
  border: none;
  outline: none;
  color: #fff;
  font-size: 15px;
}
.search-input::placeholder {
  color: #64748b;
}
.search-btn {
  background: rgba(56, 189, 248, 0.15);
  border: 1px solid rgba(56, 189, 248, 0.35);
  color: #38bdf8;
  border-radius: 16px;
  padding: 6px 14px;
  font-size: 13px;
  font-weight: 600;
  cursor: pointer;
  transition: background 0.15s;
}
.search-btn:hover {
  background: rgba(56, 189, 248, 0.28);
}
.grid {
  display: grid;
  grid-template-columns: 1fr 1fr;
  gap: 16px;
  text-align: left;
  margin-bottom: 16px;
}
@media (max-width: 640px) {
  .grid { grid-template-columns: 1fr; }
}
.card {
  background: var(--card-bg);
  backdrop-filter: blur(16px);
  border: 1px solid var(--card-border);
  border-radius: 16px;
  padding: 20px 22px;
  box-shadow: 0 8px 24px rgba(0,0,0,0.3);
  transition: border-color 0.2s, transform 0.2s;
}
.card:hover {
  border-color: rgba(56, 189, 248, 0.25);
  transform: translateY(-1px);
}
.card h2 {
  font-size: 14.5px;
  font-weight: 650;
  margin: 0 0 14px;
  display: flex;
  align-items: center;
  gap: 8px;
}
.card.danger h2 { color: #f87171; }
.card.info h2 { color: #38bdf8; }
.icon-indicator {
  font-size: 13px;
  font-weight: bold;
}
ul {
  margin: 0;
  padding-left: 18px;
  font-size: 13.5px;
  line-height: 1.7;
  color: #cbd5e1;
}
.shield-card {
  grid-column: 1 / -1;
  border-left: 3px solid #38bdf8;
  display: flex;
  align-items: center;
  gap: 16px;
  padding: 16px 20px;
}
.shield-icon {
  flex: 0 0 28px;
  display: grid;
  place-items: center;
}
.shield-icon svg {
  stroke: #38bdf8;
}
.shield-content {
  flex: 1;
}
.shield-content h3 {
  font-size: 14px;
  font-weight: 650;
  margin: 0 0 4px;
  color: #f1f5f9;
}
.shield-content p {
  margin: 0;
  font-size: 13px;
  color: var(--text-muted);
  line-height: 1.5;
}
</style>
</head>
<body>
<div class="container">
  <div class="badge-wrap">
    <svg viewBox="0 0 24 24" fill="none" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
      <path d="m5 10 2-6h10l2 6M3 10h18"/>
      <circle cx="7" cy="15" r="3.2"/>
      <circle cx="17" cy="15" r="3.2"/>
      <path d="M10.2 15h3.6"/>
    </svg>
  </div>
  <h1>{{i18n:incognito.heading}}</h1>
  <p class="intro">{{i18n:incognito.intro}}</p>

  <form class="search-bar" id="incognitoSearchForm" action="#" method="get">
    <svg class="search-icon" viewBox="0 0 24 24" fill="none" stroke="#94a3b8" stroke-width="2"><circle cx="11" cy="11" r="8"/><path d="m21 21-4.3-4.3"/></svg>
    <input type="text" class="search-input" id="searchQuery" placeholder="%1" autocomplete="off" autofocus>
    <button type="submit" class="search-btn">{{i18n:common.search}}</button>
  </form>

  <div class="grid">
    <div class="card danger">
      <h2><span class="icon-indicator">✕</span> {{i18n:incognito.wont_save}}</h2>
      <ul>
        <li>{{i18n:incognito.item_history}}</li>
        <li>{{i18n:settings.privacy.cookies_and_site_data}}</li>
        <li>{{i18n:incognito.item_forms}}</li>
        <li>{{i18n:incognito.item_session}}</li>
      </ul>
    </div>
    <div class="card info">
      <h2><span class="icon-indicator">ℹ</span> {{i18n:incognito.may_be_visible}}</h2>
      <ul>
        <li>{{i18n:incognito.visible_sites}}</li>
        <li>{{i18n:incognito.visible_admin}}</li>
        <li>{{i18n:incognito.visible_isp}}</li>
      </ul>
    </div>
    <div class="card shield-card">
      <div class="shield-icon">
        <svg width="24" height="24" viewBox="0 0 24 24" fill="none" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 22s8-4 8-10V5l-8-3-8 3v7c0 6 8 10 8 10z"/></svg>
      </div>
      <div class="shield-content">
        <h3>{{i18n:incognito.shield_title}}</h3>
        <p>{{i18n:incognito.shield_desc}}</p>
      </div>
    </div>
  </div>
</div>

<script>
let suggestionCapability = '';
window.daliniraSuggestionBridge = function(cap) {
  suggestionCapability = cap;
};
const activeEngine = %2;
// No generic page menu on the empty page; text fields keep the browser's edit
// menu and selections keep theirs.
document.addEventListener('contextmenu', function(event) {
  const field = event.target && event.target.closest ? event.target.closest('input,textarea') : null;
  if (field || String(getSelection() || '').trim()) return;
  event.preventDefault();
});
document.getElementById('incognitoSearchForm').onsubmit = function(event) {
  event.preventDefault();
  const q = document.getElementById('searchQuery').value.trim();
  if (!q) return;
  location.href = 'dalinira://navigate?q=' + encodeURIComponent(q) + '&engine=' + encodeURIComponent(activeEngine) + '&cap=' + encodeURIComponent(suggestionCapability);
};
</script>
</body>
</html>)INCOGNITO")).arg(placeholder, jsonStringLiteral(engine));
}
