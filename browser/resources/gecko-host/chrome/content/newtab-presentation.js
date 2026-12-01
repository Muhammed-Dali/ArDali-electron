/* Fixed, content-only presentation code. It has no native API or request bridge. */
'use strict';
(() => {
 const $=id=>document.getElementById(id.startsWith('#')?id.slice(1):id);
 let state=null,editing=null,pendingShortcut=null,activeWpCategory='dalinira';const icons=new Map();
 const svgUriCache=new Map();
 function svgBg(svg){if(!svgUriCache.has(svg))svgUriCache.set(svg,'url("data:image/svg+xml;charset=utf-8,'+encodeURIComponent(svg)+'")');return svgUriCache.get(svg);}
 const langCode=()=>(document.documentElement.lang||'tr').slice(0,2).toLowerCase();
 const loc=(tr,en,fr,ar)=>{const l=langCode();return l==='en'?en:l==='fr'?fr:l==='ar'?ar:tr;};
 const BUILTIN_THEMES=[
  {id:'default',cat:'classic',n:['DaliNira Varsayılan','DaliNira Default','DaliNira par défaut','DaliNira الافتراضي'],fill:'linear-gradient(135deg,#1d4ed8,#38bdf8)'},
  {id:'midnight-black',cat:'classic',n:['Gece Siyahı','Midnight Black','Noir minuit','أسود منتصف الليل'],fill:'linear-gradient(135deg,#090b10,#232936)'},
  {id:'dark-gray',cat:'classic',n:['Koyu Gri','Dark Gray','Gris foncé','رمادي داكن'],fill:'linear-gradient(135deg,#27272a,#52525b)'},
  {id:'light-gray',cat:'classic',n:['Açık Gri','Light Gray','Gris clair','رمادي فاتح'],fill:'linear-gradient(135deg,#e2e8f0,#94a3b8)'},
  {id:'pure-white',cat:'classic',n:['Saf Beyaz','Pure White','Blanc pur','أبيض نقي'],fill:'linear-gradient(135deg,#ffffff,#dce6f2)'},
  {id:'midnight-blue',cat:'classic',n:['Gece Mavisi','Midnight Blue','Bleu nuit','أزرق ليلي'],fill:'linear-gradient(135deg,#0f172a,#1e3a8a)'},
  {id:'purple',cat:'colorful',n:['Mor','Purple','Violet','بنفسجي'],fill:'linear-gradient(135deg,#581c87,#a855f7)'},
  {id:'lavender',cat:'colorful',n:['Lavanta','Lavender','Lavande','لافندر'],fill:'linear-gradient(135deg,#7c3aed,#c4b5fd)'},
  {id:'burgundy',cat:'colorful',n:['Bordo','Burgundy','Bordeaux','عنابي'],fill:'linear-gradient(135deg,#6b122c,#be123c)'},
  {id:'red',cat:'colorful',n:['Kırmızı','Red','Rouge','أحمر'],fill:'linear-gradient(135deg,#991b1b,#ef4444)'},
  {id:'orange',cat:'colorful',n:['Turuncu','Orange','Orange','برتقالي'],fill:'linear-gradient(135deg,#9a3412,#f97316)'},
  {id:'gold',cat:'colorful',n:['Altın','Gold','Or','ذهبي'],fill:'linear-gradient(135deg,#854d0e,#eab308)'},
  {id:'yellow',cat:'colorful',n:['Sarı','Yellow','Jaune','أصفر'],fill:'linear-gradient(135deg,#ca8a04,#fde047)'},
  {id:'green',cat:'colorful',n:['Yeşil','Green','Vert','أخضر'],fill:'linear-gradient(135deg,#166534,#22c55e)'},
  {id:'emerald',cat:'colorful',n:['Zümrüt','Emerald','Émeraude','زمردي'],fill:'linear-gradient(135deg,#065f46,#10b981)'},
  {id:'turquoise',cat:'colorful',n:['Turkuaz','Turquoise','Turquoise','فيروزي'],fill:'linear-gradient(135deg,#0f766e,#2dd4bf)'},
  {id:'cyan',cat:'colorful',n:['Camgöbeği','Cyan','Cyan','سماوي'],fill:'linear-gradient(135deg,#0e7490,#22d3ee)'},
  {id:'blue',cat:'colorful',n:['Mavi','Blue','Bleu','أزرق'],fill:'linear-gradient(135deg,#1d4ed8,#3b82f6)'},
  {id:'navy',cat:'colorful',n:['Lacivert','Navy','Bleu marine','كحلي'],fill:'linear-gradient(135deg,#1e1b4b,#4338ca)'},
  {id:'pink',cat:'colorful',n:['Pembe','Pink','Rose','وردي'],fill:'linear-gradient(135deg,#9d174d,#ec4899)'},
  {id:'grad-purple-blue',cat:'gradient',n:['Mor–Mavi','Purple–Blue','Violet–Bleu','بنفسجي–أزرق'],fill:'linear-gradient(135deg,#7c3aed,#2563eb)'},
  {id:'grad-red-orange',cat:'gradient',n:['Kırmızı–Turuncu','Red–Orange','Rouge–Orange','أحمر–برتقالي'],fill:'linear-gradient(135deg,#dc2626,#f97316)'},
  {id:'grad-blue-turquoise',cat:'gradient',n:['Mavi–Turkuaz','Blue–Turquoise','Bleu–Turquoise','أزرق–فيروزي'],fill:'linear-gradient(135deg,#1d4ed8,#14b8a6)'},
  {id:'grad-black-purple',cat:'gradient',n:['Siyah–Mor','Black–Purple','Noir–Violet','أسود–بنفسجي'],fill:'linear-gradient(135deg,#09090b,#7e22ce)'},
  {id:'grad-green-black',cat:'gradient',n:['Yeşil–Siyah','Green–Black','Vert–Noir','أخضر–أسود'],fill:'linear-gradient(135deg,#090d0b,#15803d)'},
  {id:'grad-sunset',cat:'gradient',n:['Gün Batımı','Sunset','Coucher de soleil','غروب الشمس'],fill:'linear-gradient(135deg,#be185d,#f59e0b)'},
  {id:'grad-aurora',cat:'gradient',n:['Kuzey Işıkları','Northern Lights','Aurores boréales','الشفق القطبي'],fill:'linear-gradient(135deg,#0f766e,#4ade80)'},
  {id:'grad-night-sky',cat:'gradient',n:['Gece Gökyüzü','Night Sky','Ciel nocturne','سماء الليل'],fill:'linear-gradient(135deg,#0f172a,#4f46e5)'}
 ];
 const themeLabel=t=>loc(t.n[0],t.n[1],t.n[2],t.n[3]);
 const WP_SVGS={
  'dalinira-prism':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1"><stop offset="0%" stop-color="#0a1026"/><stop offset="55%" stop-color="#152b5c"/><stop offset="100%" stop-color="#0b4668"/></linearGradient><linearGradient id="p" x1="0" y1="0" x2="1" y2="1"><stop offset="0%" stop-color="#38bdf8" stop-opacity=".42"/><stop offset="100%" stop-color="#8b5cf6" stop-opacity=".18"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#g)"/><polygon points="960,120 1560,960 360,960" fill="url(#p)"/><polygon points="1180,200 1780,820 760,880" fill="#22d3ee" fill-opacity=".14"/><polygon points="240,180 920,640 160,920" fill="#6366f1" fill-opacity=".16"/></svg>',
  'dalinira-aurora-wave':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="b" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#070d1f"/><stop offset="100%" stop-color="#0e223d"/></linearGradient><linearGradient id="w" x1="0" y1="0" x2="1" y2="0"><stop offset="0%" stop-color="#06b6d4" stop-opacity=".55"/><stop offset="50%" stop-color="#8b5cf6" stop-opacity=".45"/><stop offset="100%" stop-color="#ec4899" stop-opacity=".35"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#b)"/><path d="M0 640 C420 420 760 820 1240 540 C1560 360 1760 520 1920 440 L1920 1080 L0 1080 Z" fill="url(#w)"/><path d="M0 780 C520 580 980 920 1440 660 C1680 540 1820 620 1920 580 L1920 1080 L0 1080 Z" fill="#38bdf8" fill-opacity=".22"/></svg>',
  'dalinira-obsidian':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><radialGradient id="r" cx="72%" cy="28%" r="65%"><stop offset="0%" stop-color="#25344d"/><stop offset="60%" stop-color="#0f1724"/><stop offset="100%" stop-color="#070b12"/></radialGradient></defs><rect width="1920" height="1080" fill="url(#r)"/><g fill="none" stroke="#58a6c7" stroke-opacity=".16" stroke-width="2"><polygon points="960,140 1320,348 1320,764 960,972 600,764 600,348"/><polygon points="960,260 1216,408 1216,704 960,852 704,704 704,408"/><polygon points="960,380 1112,468 1112,644 960,732 808,644 808,468"/></g></svg>',
  'abstract-ribbons':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="bg" x1="0" y1="0" x2="1" y2="1"><stop offset="0%" stop-color="#070a0f"/><stop offset="100%" stop-color="#171d24"/></linearGradient><linearGradient id="rb" x1="0" y1="0" x2="1" y2="0"><stop offset="0%" stop-color="#0d1117"/><stop offset="45%" stop-color="#3c4654"/><stop offset="70%" stop-color="#182029"/><stop offset="100%" stop-color="#526070"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#bg)"/><path d="M-80 280 C440 80 860 540 1380 260 C1660 110 1840 180 2000 120 L2000 420 C1760 520 1420 420 1120 620 C720 880 340 480 -80 620 Z" fill="url(#rb)" opacity=".88"/><path d="M-80 680 C480 460 960 880 1520 560 C1760 420 1880 480 2000 440 L2000 760 C1680 900 1240 760 860 960 C460 1140 180 860 -80 940 Z" fill="url(#rb)" opacity=".72"/></svg>',
  'abstract-geo':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1"><stop offset="0%" stop-color="#1d1838"/><stop offset="50%" stop-color="#2f235c"/><stop offset="100%" stop-color="#13314a"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#g)"/><circle cx="1440" cy="300" r="340" fill="#ec4899" fill-opacity=".24"/><circle cx="460" cy="780" r="380" fill="#38bdf8" fill-opacity=".22"/><rect x="640" y="180" width="520" height="520" rx="72" transform="rotate(24 900 440)" fill="#a855f7" fill-opacity=".18" stroke="#ffffff" stroke-opacity=".15" stroke-width="3"/></svg>',
  'abstract-waves':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1"><stop offset="0%" stop-color="#0b1d2e"/><stop offset="100%" stop-color="#1b3b54"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#g)"/><g fill="none" stroke="#7dd3fc" stroke-width="3"><path d="M0 240 Q480 120 960 260 T1920 220" opacity=".28"/><path d="M0 340 Q480 220 960 360 T1920 320" opacity=".36"/><path d="M0 440 Q480 320 960 460 T1920 420" opacity=".44"/><path d="M0 540 Q480 420 960 560 T1920 520" opacity=".52"/><path d="M0 640 Q480 520 960 660 T1920 620" opacity=".42"/><path d="M0 740 Q480 620 960 760 T1920 720" opacity=".32"/></g></svg>',
  'abstract-mesh':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><radialGradient id="a" cx="25%" cy="30%" r="55%"><stop offset="0%" stop-color="#f43f5e" stop-opacity=".68"/><stop offset="100%" stop-color="#0f172a" stop-opacity="0"/></radialGradient><radialGradient id="b" cx="78%" cy="68%" r="58%"><stop offset="0%" stop-color="#38bdf8" stop-opacity=".65"/><stop offset="100%" stop-color="#0f172a" stop-opacity="0"/></radialGradient><radialGradient id="c" cx="55%" cy="25%" r="48%"><stop offset="0%" stop-color="#a855f7" stop-opacity=".55"/><stop offset="100%" stop-color="#0f172a" stop-opacity="0"/></radialGradient></defs><rect width="1920" height="1080" fill="#0d1324"/><rect width="1920" height="1080" fill="url(#a)"/><rect width="1920" height="1080" fill="url(#b)"/><rect width="1920" height="1080" fill="url(#c)"/></svg>',
  'space-eclipse':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><rect width="1920" height="1080" fill="#09070d"/><g fill="#fff" opacity=".7"><circle cx="240" cy="180" r="2"/><circle cx="540" cy="120" r="1.5"/><circle cx="880" cy="210" r="2"/><circle cx="1340" cy="150" r="1.8"/><circle cx="1640" cy="240" r="2.2"/><circle cx="380" cy="840" r="1.6"/><circle cx="1520" cy="860" r="2"/><circle cx="1080" cy="910" r="1.4"/></g><circle cx="420" cy="640" r="46" fill="#d4d4d8"/><circle cx="440" cy="640" r="44" fill="#09070d"/><circle cx="670" cy="540" r="54" fill="#c2524c"/><circle cx="700" cy="540" r="48" fill="#09070d"/><circle cx="960" cy="480" r="66" fill="#b93a48"/><circle cx="960" cy="480" r="58" fill="#3a121c"/><circle cx="1250" cy="540" r="54" fill="#d97772"/><circle cx="1222" cy="540" r="48" fill="#09070d"/><circle cx="1500" cy="640" r="46" fill="#e5e7eb"/><circle cx="1478" cy="640" r="44" fill="#09070d"/></svg>',
  'space-nebula':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><radialGradient id="n1" cx="32%" cy="42%" r="54%"><stop offset="0%" stop-color="#9333ea" stop-opacity=".68"/><stop offset="60%" stop-color="#312e81" stop-opacity=".34"/><stop offset="100%" stop-color="#050816" stop-opacity="0"/></radialGradient><radialGradient id="n2" cx="72%" cy="56%" r="50%"><stop offset="0%" stop-color="#06b6d4" stop-opacity=".58"/><stop offset="100%" stop-color="#050816" stop-opacity="0"/></radialGradient></defs><rect width="1920" height="1080" fill="#050816"/><rect width="1920" height="1080" fill="url(#n1)"/><rect width="1920" height="1080" fill="url(#n2)"/><g fill="#fff" opacity=".82"><circle cx="180" cy="210" r="2"/><circle cx="420" cy="340" r="1.5"/><circle cx="660" cy="180" r="2.2"/><circle cx="940" cy="290" r="1.6"/><circle cx="1240" cy="190" r="2.4"/><circle cx="1580" cy="310" r="1.8"/><circle cx="1710" cy="680" r="2"/><circle cx="780" cy="820" r="1.6"/><circle cx="310" cy="760" r="2"/></g></svg>',
  'space-ringed':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="s" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#060b1a"/><stop offset="100%" stop-color="#131e3d"/></linearGradient><radialGradient id="pl" cx="38%" cy="34%" r="65%"><stop offset="0%" stop-color="#fbbf24"/><stop offset="55%" stop-color="#b45309"/><stop offset="100%" stop-color="#27141f"/></radialGradient></defs><rect width="1920" height="1080" fill="url(#s)"/><g fill="#fff" opacity=".75"><circle cx="260" cy="190" r="2"/><circle cx="590" cy="280" r="1.5"/><circle cx="1440" cy="160" r="2"/><circle cx="1720" cy="420" r="1.8"/><circle cx="340" cy="820" r="2"/></g><ellipse cx="1180" cy="540" rx="460" ry="96" transform="rotate(-18 1180 540)" fill="none" stroke="#fde68a" stroke-opacity=".42" stroke-width="26"/><circle cx="1180" cy="540" r="200" fill="url(#pl)"/><path d="M750 676 A460 96 -18 0 0 1610 404" fill="none" stroke="#fcd34d" stroke-opacity=".68" stroke-width="18"/></svg>',
  'space-galaxy':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><radialGradient id="core" cx="50%" cy="50%" r="52%"><stop offset="0%" stop-color="#fef3c7" stop-opacity=".9"/><stop offset="22%" stop-color="#818cf8" stop-opacity=".55"/><stop offset="58%" stop-color="#1e1b4b" stop-opacity=".35"/><stop offset="100%" stop-color="#050711" stop-opacity="0"/></radialGradient></defs><rect width="1920" height="1080" fill="#050711"/><ellipse cx="960" cy="540" rx="760" ry="280" transform="rotate(-22 960 540)" fill="url(#core)"/><g fill="#fff" opacity=".8"><circle cx="320" cy="240" r="2"/><circle cx="620" cy="140" r="1.8"/><circle cx="1290" cy="210" r="2.2"/><circle cx="1610" cy="360" r="1.6"/><circle cx="480" cy="840" r="2"/><circle cx="1390" cy="860" r="2.2"/></g></svg>',
  'nature-mountains':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="sky" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#1e2952"/><stop offset="52%" stop-color="#6b4b7a"/><stop offset="100%" stop-color="#e59a74"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#sky)"/><circle cx="1460" cy="280" r="76" fill="#fde68a" opacity=".85"/><polygon points="0,780 340,460 720,760 1120,390 1560,720 1920,480 1920,1080 0,1080" fill="#2d3458"/><polygon points="0,860 440,560 880,840 1340,520 1920,820 1920,1080 0,1080" fill="#1b233d"/><polygon points="0,950 560,700 1080,920 1580,680 1920,890 1920,1080 0,1080" fill="#101728"/></svg>',
  'nature-forest':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="sk" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#0c2623"/><stop offset="60%" stop-color="#1d544c"/><stop offset="100%" stop-color="#6ca89a"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#sk)"/><path d="M0 640 L160 520 L310 620 L480 480 L670 610 L860 500 L1080 620 L1320 470 L1540 600 L1740 500 L1920 620 L1920 1080 L0 1080 Z" fill="#133b35"/><path d="M0 780 L210 640 L420 770 L640 610 L890 760 L1140 620 L1410 770 L1660 630 L1920 780 L1920 1080 L0 1080 Z" fill="#0b2623"/><path d="M0 900 L280 770 L560 910 L840 760 L1160 900 L1490 770 L1760 890 L1920 820 L1920 1080 L0 1080 Z" fill="#061716"/></svg>',
  'nature-lake':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="sk" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#102a43"/><stop offset="54%" stop-color="#3b7a9e"/><stop offset="100%" stop-color="#b8dce8"/></linearGradient><linearGradient id="lk" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#2c6382"/><stop offset="100%" stop-color="#0b1e2e"/></linearGradient></defs><rect width="1920" height="620" fill="url(#sk)"/><polygon points="0,620 460,320 920,620 1380,290 1920,620" fill="#1f445c"/><rect y="620" width="1920" height="460" fill="url(#lk)"/><polygon points="0,620 460,900 920,620 1380,920 1920,620" fill="#132e42" opacity=".45"/></svg>',
  'nature-waterfall':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="bg" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#102b2a"/><stop offset="100%" stop-color="#081b21"/></linearGradient><linearGradient id="wf" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#e0f2fe" stop-opacity=".82"/><stop offset="100%" stop-color="#38bdf8" stop-opacity=".22"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#bg)"/><polygon points="0,160 820,240 760,1080 0,1080" fill="#133432"/><polygon points="1920,140 1120,240 1180,1080 1920,1080" fill="#102d2b"/><rect x="820" y="220" width="300" height="860" fill="url(#wf)"/><ellipse cx="970" cy="980" rx="460" ry="110" fill="#bae6fd" fill-opacity=".28"/></svg>',
  'photo-storm-sky':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="st" x1="0" y1="0" x2="1" y2="1"><stop offset="0%" stop-color="#19203d"/><stop offset="48%" stop-color="#354275"/><stop offset="100%" stop-color="#121526"/></linearGradient><radialGradient id="cl" cx="62%" cy="38%" r="48%"><stop offset="0%" stop-color="#c7d2fe" stop-opacity=".52"/><stop offset="55%" stop-color="#6366f1" stop-opacity=".25"/><stop offset="100%" stop-color="#121526" stop-opacity="0"/></radialGradient></defs><rect width="1920" height="1080" fill="url(#st)"/><rect width="1920" height="1080" fill="url(#cl)"/><path d="M0 780 Q380 610 780 740 T1520 690 T1920 760 L1920 1080 L0 1080 Z" fill="#0d1120" opacity=".78"/><path d="M1180 280 L1110 470 L1175 470 L1085 690 L1215 440 L1155 440 Z" fill="#e0e7ff" opacity=".72"/></svg>',
  'photo-golden-dunes':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="sk" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#5c2839"/><stop offset="52%" stop-color="#c96b45"/><stop offset="100%" stop-color="#f5c27a"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#sk)"/><path d="M0 640 C420 510 820 720 1320 560 C1620 470 1800 540 1920 520 L1920 1080 L0 1080 Z" fill="#b85a32"/><path d="M0 790 C520 660 1040 870 1560 700 C1740 640 1860 680 1920 660 L1920 1080 L0 1080 Z" fill="#8c3c22"/><path d="M0 920 C620 820 1240 980 1920 840 L1920 1080 L0 1080 Z" fill="#592216"/></svg>',
  'photo-ocean-horizon':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="sk" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#16325b"/><stop offset="60%" stop-color="#3a7ca5"/><stop offset="100%" stop-color="#f2b880"/></linearGradient><linearGradient id="sea" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#1e4b6e"/><stop offset="100%" stop-color="#091a2b"/></linearGradient></defs><rect width="1920" height="600" fill="url(#sk)"/><circle cx="960" cy="590" r="120" fill="#fde68a" opacity=".75"/><rect y="600" width="1920" height="480" fill="url(#sea)"/><ellipse cx="960" cy="680" rx="220" ry="26" fill="#fde68a" opacity=".28"/></svg>',
  'photo-alpine-dawn':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="sk" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#2c3e6b"/><stop offset="55%" stop-color="#8b6b99"/><stop offset="100%" stop-color="#f3c6c6"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#sk)"/><polygon points="0,780 540,390 1020,760 1480,430 1920,740 1920,1080 0,1080" fill="#3a4c6e"/><polygon points="540,390 660,480 540,510 430,470" fill="#f8fafc" opacity=".82"/><polygon points="1480,430 1590,510 1480,535 1380,500" fill="#f8fafc" opacity=".8"/><polygon points="0,880 760,640 1320,860 1920,690 1920,1080 0,1080" fill="#1e2b42"/></svg>',
  'minimal-paper':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1"><stop offset="0%" stop-color="#f7f5f0"/><stop offset="100%" stop-color="#e8e3d9"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#g)"/></svg>',
  'minimal-mist':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="g" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#dbe7f0"/><stop offset="100%" stop-color="#b6cadb"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#g)"/></svg>',
  'minimal-charcoal':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><radialGradient id="g" cx="50%" cy="40%" r="70%"><stop offset="0%" stop-color="#272c35"/><stop offset="100%" stop-color="#12151b"/></radialGradient></defs><rect width="1920" height="1080" fill="url(#g)"/></svg>',
  'minimal-horizon':'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1920 1080"><defs><linearGradient id="g" x1="0" y1="0" x2="0" y2="1"><stop offset="0%" stop-color="#172030"/><stop offset="56%" stop-color="#25344b"/><stop offset="100%" stop-color="#0f1520"/></linearGradient></defs><rect width="1920" height="1080" fill="url(#g)"/><line x1="0" y1="600" x2="1920" y2="600" stroke="#94a3b8" stroke-opacity=".35" stroke-width="2"/></svg>'
 };
 const WP_GRADIENTS={
  'gradient-violet':'linear-gradient(135deg,#251558,#7d2fe4 55%,#da3198)',
  'gradient-aurora':'linear-gradient(135deg,#063d62,#087f78 55%,#69c67a)',
  'gradient-ocean':'linear-gradient(135deg,#172a77,#176ca4 52%,#26b3c7)',
  'gradient-sunset':'linear-gradient(135deg,#5b1838,#c44b43 52%,#f0a13b)',
  'gradient-emerald-night':'linear-gradient(135deg,#071a16,#0f5c47 52%,#34d399)',
  'gradient-rose-gold':'linear-gradient(135deg,#4c1d32,#b85d79 52%,#f4c7a1)',
  'solid-indigo':'linear-gradient(#2638b8,#2638b8)',
  'solid-magenta':'linear-gradient(#a51d83,#a51d83)',
  'solid-teal':'linear-gradient(#087f78,#087f78)',
  'solid-ember':'linear-gradient(#a34420,#a34420)',
  'solid-sky':'linear-gradient(#1d7fd8,#1d7fd8)',
  'solid-slate':'linear-gradient(#334155,#334155)'
 };
 const WP_CATEGORIES={
  dalinira:[
   {id:'builtin',n:['Flow','Flow','Flow','Flow']},
   {id:'dalinira-prism',n:['DaliNira Prizma','DaliNira Prism','Prisme DaliNira','منشور DaliNira']},
   {id:'dalinira-aurora-wave',n:['DaliNira Dalga','DaliNira Wave','Vague DaliNira','موجة DaliNira']},
   {id:'dalinira-obsidian',n:['DaliNira Obsidyen','DaliNira Obsidian','Obsidienne DaliNira','أوبسيديان DaliNira']}
  ],
  abstract:[
   {id:'abstract-ribbons',n:['İpek Şeritler','Silk Ribbons','Rubans de soie','أشرطة حريرية']},
   {id:'abstract-geo',n:['Geometrik Katmanlar','Geometric Layers','Couches géométriques','طبقات هندسية']},
   {id:'abstract-waves',n:['Akışkan Çizgiler','Fluid Lines','Lignes fluides','خطوط انسيابية']},
   {id:'abstract-mesh',n:['Kromatik Ağ','Chromatic Mesh','Maillage chromatique','شبكة لونية']}
  ],
  space:[
   {id:'space-eclipse',n:['Ay Tutulması','Lunar Eclipse','Éclipse lunaire','خسوف القمر']},
   {id:'space-nebula',n:['Kozmik Bulutsu','Cosmic Nebula','Nébuleuse cosmique','سديم كوني']},
   {id:'space-ringed',n:['Halkalı Gezegen','Ringed Planet','Planète à anneaux','كوكب بحلقات']},
   {id:'space-galaxy',n:['Sarmal Galaksi','Spiral Galaxy','Galaxie spirale','مجرة حلزونية']}
  ],
  nature:[
   {id:'nature-mountains',n:['Alacakaranlık Dağları','Dusk Mountains','Montagnes crépusculaires','جبال الغسق']},
   {id:'nature-forest',n:['Sisli Orman','Misty Forest','Forêt brumeuse','غابة ضبابية']},
   {id:'nature-lake',n:['Alp Gölü','Alpine Lake','Lac alpin','بحيرة جبلية']},
   {id:'nature-waterfall',n:['Şelale Vadisi','Waterfall Valley','Vallée des cascades','وادي الشلال']}
  ],
  photography:[
   {id:'photo-storm-sky',n:['Fırtına Gökyüzü','Storm Sky','Ciel orageux','سماء عاصفة']},
   {id:'photo-golden-dunes',n:['Altın Kumullar','Golden Dunes','Dunes dorées','كثبان ذهبية']},
   {id:'photo-ocean-horizon',n:['Okyanus Ufku','Ocean Horizon','Horizon océanique','أفق المحيط']},
   {id:'photo-alpine-dawn',n:['Şafak Zirvesi','Alpine Dawn','Aube alpine','فجر القمم']}
  ],
  gradient:[
   {id:'gradient-violet',n:['Menekşe','Violet','Violet','بنفسجي']},
   {id:'gradient-aurora',n:['Kuzey Işıkları','Aurora','Aurore','شفق']},
   {id:'gradient-ocean',n:['Okyanus','Ocean','Océan','محيط']},
   {id:'gradient-sunset',n:['Gün Batımı','Sunset','Coucher de soleil','غروب']},
   {id:'gradient-emerald-night',n:['Zümrüt Gece','Emerald Night','Nuit émeraude','ليل زمردي']},
   {id:'gradient-rose-gold',n:['Gül Altını','Rose Gold','Or rose','ذهب وردي']}
  ],
  colors:[],
  minimal:[
   {id:'minimal-paper',n:['Yumuşak Kâğıt','Soft Paper','Papier doux','ورق ناعم']},
   {id:'minimal-mist',n:['Kuzey Sisi','Nordic Mist','Brume nordique','ضباب شمالي']},
   {id:'minimal-charcoal',n:['Mat Kömür','Matte Charcoal','Charbon mat','فحم مطفي']},
   {id:'minimal-horizon',n:['Sessiz Çizgi','Quiet Horizon','Horizon calme','أفق هادئ']}
  ]
 };
 function wallpaperBgValue(id){
  if(id==='builtin'){const img=$('builtin-background-card')?.querySelector('img')?.getAttribute('src');return img?'url("'+img+'")':'';}
  if(WP_SVGS[id])return svgBg(WP_SVGS[id]);
  if(WP_GRADIENTS[id])return WP_GRADIENTS[id];
  return '';
 }
 function categoryForWallpaper(src){
  if(src==='custom'||(src&&src.startsWith('user-')))return 'my-images';
  if(src==='custom-color'||(src&&src.startsWith('solid-')))return 'colors';
  for(const [cat,items] of Object.entries(WP_CATEGORIES))if(items.some(i=>i.id===src))return cat;
  return 'dalinira';
 }
 function makeHexButton(id,label,fillCss,active,withCaption){
  const wrap=document.createElement('div');wrap.className='hex-swatch-item';
  const btn=document.createElement('button');btn.type='button';btn.className='hex-swatch'+(active?' active':'');
  btn.dataset.themeId=id;btn.title=label;btn.setAttribute('aria-label',label);btn.setAttribute('aria-pressed',String(active));
  const ring=document.createElement('span');ring.className='hex-swatch-ring';ring.setAttribute('aria-hidden','true');
  const inner=document.createElement('span');inner.className='hex-swatch-inner';
  const fill=document.createElement('span');fill.className='hex-swatch-fill';fill.style.setProperty('--hex-fill',fillCss);
  inner.append(fill);ring.append(inner);btn.append(ring);wrap.append(btn);
  if(withCaption){const cap=document.createElement('span');cap.className='hex-swatch-caption';cap.textContent=label;wrap.append(cap);}
  return wrap;
 }
 function hexLum(hex){if(!/^#[0-9a-fA-F]{6}$/.test(hex||''))return 0;const ch=[1,3,5].map(i=>{const v=parseInt(hex.slice(i,i+2),16)/255;return v<=0.03928?v/12.92:Math.pow((v+0.055)/1.055,2.4);});return 0.2126*ch[0]+0.7152*ch[1]+0.0722*ch[2];}
 function hexContrast(a,b){const l1=hexLum(a),l2=hexLum(b);return (Math.max(l1,l2)+0.05)/(Math.min(l1,l2)+0.05);}
 function updateCustomBuilderPreview(){
  const badge=$('ct-contrast-status'),panel=document.querySelector('[data-category-panel="themes"]');
  const bg=$('ct-bg')?.value||'#161f2e',tx=$('ct-text')?.value||'#edf4fb';
  if(badge&&panel){
   const ratio=hexContrast(tx,bg);
   badge.textContent=(ratio>=4.5?(panel.dataset.contrastSafe||'OK'):(panel.dataset.contrastAuto||'Auto'))+' ('+ratio.toFixed(1)+':1)';
  }
  const pv=$('theme-live-preview');
  if(pv&&!$('custom-theme-builder')?.hidden){
   pv.style.setProperty('--pv-window',bg);
   pv.style.setProperty('--pv-card',$('ct-card')?.value||'#202d40');
   pv.style.setProperty('--pv-border',$('ct-border')?.value||'#3b4f69');
   pv.style.setProperty('--pv-text',tx);
   pv.style.setProperty('--pv-accent',$('ct-accent')?.value||'#58a6c7');
   pv.style.setProperty('--pv-grad1',$('ct-grad1')?.value||'#1d4ed8');
   pv.style.setProperty('--pv-grad2',$('ct-grad2')?.value||'#38bdf8');
   if($('theme-preview-name'))$('theme-preview-name').textContent=($('custom-theme-name')?.value||'').trim()||'DaliNira';
  }
 }
 function initCategoryPreviews(){
  const map={abstract:'abstract-ribbons',space:'space-eclipse',nature:'nature-mountains',photography:'photo-storm-sky',minimal:'minimal-horizon'};
  for(const [cat,wpId] of Object.entries(map)){
   const el=$('wp-cat-preview-'+cat);
   if(el&&!el.style.backgroundImage)el.style.backgroundImage=wallpaperBgValue(wpId);
  }
 }
 function renderThemeUI(s){
  const activeId=s.visual?.activeThemeId||'default';
  const customThemes=Array.isArray(s.themes?.custom)?s.themes.custom:[];
  const activeObj=s.themes?.active||null;
  // Apply active theme accent tokens to the live New Tab document.
  const root=document.documentElement.style;
  if(activeObj&&activeObj.isDefault===false){
   const fg=hexContrast('#ffffff',activeObj.accent)>=hexContrast('#0b1620',activeObj.accent)?'#ffffff':'#0b1620';
   root.setProperty('--accent',activeObj.accent);
   root.setProperty('--accent-fg',fg);
   root.setProperty('--ntp-card-icon-fg',activeObj.accent);
   root.setProperty('--ntp-card-icon-bg','color-mix(in srgb,'+activeObj.accent+' 16%,transparent)');
   root.setProperty('--ntp-surface-border',activeObj.border);
   root.setProperty('--ntp-card-border',activeObj.border);
  }else{
   root.removeProperty('--accent');
   root.removeProperty('--accent-fg');
   root.removeProperty('--ntp-card-icon-fg');
   root.removeProperty('--ntp-card-icon-bg');
   root.removeProperty('--ntp-surface-border');
   root.removeProperty('--ntp-card-border');
  }
  const pv=$('theme-live-preview');
  if(pv&&activeObj&&$('custom-theme-builder')?.hidden!==false){
   pv.style.setProperty('--pv-window',activeObj.background);
   pv.style.setProperty('--pv-card',activeObj.card);
   pv.style.setProperty('--pv-border',activeObj.border);
   pv.style.setProperty('--pv-text',activeObj.text);
   pv.style.setProperty('--pv-accent',activeObj.accent);
   pv.style.setProperty('--pv-grad1',activeObj.gradientStart);
   pv.style.setProperty('--pv-grad2',activeObj.gradientEnd);
   if($('theme-preview-name'))$('theme-preview-name').textContent=activeObj.name;
  }
  const quickRow=$('quick-hex-themes');
  if(quickRow){
   quickRow.replaceChildren();
   const quickIds=['default','purple','blue','emerald','grad-sunset','midnight-black'];
   if(!quickIds.includes(activeId)){
    const foundBuiltin=BUILTIN_THEMES.find(t=>t.id===activeId);
    if(foundBuiltin)quickIds[5]=activeId;
   }
   for(const tid of quickIds){
    const t=BUILTIN_THEMES.find(x=>x.id===tid);if(!t)continue;
    quickRow.append(makeHexButton(t.id,themeLabel(t),t.fill,t.id===activeId,false));
   }
  }
  const quickCustomWrap=$('quick-custom-themes-wrap'),quickCustomRow=$('quick-custom-hex-themes');
  if(quickCustomWrap&&quickCustomRow){
   quickCustomRow.replaceChildren();
   quickCustomWrap.hidden=customThemes.length===0;
   for(const ct of customThemes.slice(0,6)){
    const fill='linear-gradient(135deg,'+ct.gradientStart+','+ct.gradientEnd+')';
    quickCustomRow.append(makeHexButton(ct.id,ct.name,fill,ct.id===activeId,false));
   }
  }
  const catTargets={classic:$('themes-grid-classic'),colorful:$('themes-grid-colorful'),gradient:$('themes-grid-gradient')};
  for(const [cat,container] of Object.entries(catTargets)){
   if(!container)continue;
   container.replaceChildren();
   for(const t of BUILTIN_THEMES.filter(x=>x.cat===cat)){
    container.append(makeHexButton(t.id,themeLabel(t),t.fill,t.id===activeId,true));
   }
  }
  const customSec=$('themes-section-custom'),customList=$('themes-list-custom'),panel=document.querySelector('[data-category-panel="themes"]');
  if(customSec&&customList){
   customList.replaceChildren();
   customSec.hidden=customThemes.length===0;
   for(const ct of customThemes){
    const row=document.createElement('div');row.className='custom-theme-row';
    const fill='linear-gradient(135deg,'+ct.gradientStart+','+ct.gradientEnd+')';
    const sw=makeHexButton(ct.id,ct.name,fill,ct.id===activeId,false).firstChild;
    const nm=document.createElement('span');nm.className='custom-theme-name';nm.textContent=ct.name;
    const acts=document.createElement('div');acts.className='custom-theme-actions';
    const ed=document.createElement('button');ed.type='button';ed.dataset.customThemeEdit=ct.id;ed.textContent=panel?.dataset.editLabel||'Edit';
    const del=document.createElement('button');del.type='button';del.dataset.customThemeDelete=ct.id;del.textContent=panel?.dataset.deleteLabel||'Remove';
    acts.append(ed,del);row.append(sw,nm,acts);customList.append(row);
   }
  }
 }
 function updateWpTabScrollButtons(){
  const tabs=$('wp-category-tabs'),prev=$('wp-tabs-prev'),next=$('wp-tabs-next');
  if(!tabs||!prev||!next)return;
  const maxScroll=Math.max(0,tabs.scrollWidth-tabs.clientWidth);
  prev.hidden=tabs.scrollLeft<=2;
  next.hidden=maxScroll<=2||tabs.scrollLeft>=maxScroll-2;
 }
 function scrollActiveWpTabIntoView(smooth){
  const tabs=$('wp-category-tabs');
  if(!tabs||tabs.clientWidth<=0)return;
  const active=tabs.querySelector('.wp-cat-tab.active');
  if(active){
   const maxScroll=Math.max(0,tabs.scrollWidth-tabs.clientWidth);
   const tr=tabs.getBoundingClientRect(),ar=active.getBoundingClientRect();
   const target=Math.max(0,Math.min(maxScroll,tabs.scrollLeft+(ar.left-tr.left)-(tr.width-ar.width)/2));
   tabs.scrollTo({left:target,behavior:smooth?'smooth':'auto'});
  }
  updateWpTabScrollButtons();
  setTimeout(updateWpTabScrollButtons,smooth?280:30);
 }
 function renderWallpaperCategoryView(cat,scrollIntoView){
  activeWpCategory=cat||'dalinira';
  const src=state?.visual?.backgroundSource||'builtin';
  for(const tab of document.querySelectorAll('[data-wp-tab]')){
   const active=tab.dataset.wpTab===activeWpCategory;
   tab.classList.toggle('active',active);tab.setAttribute('aria-selected',String(active));
  }
  if(scrollIntoView)requestAnimationFrame(()=>scrollActiveWpTabIntoView(true));
  else updateWpTabScrollButtons();
  const itemsWrap=$('wp-category-items-wrap'),grid=$('wp-gallery-grid'),colorsEx=$('wp-colors-extras'),myPanel=$('wp-my-images-panel');
  if(colorsEx)colorsEx.hidden=activeWpCategory!=='colors';
  if(myPanel)myPanel.hidden=activeWpCategory!=='my-images';
  if(itemsWrap)itemsWrap.hidden=activeWpCategory==='colors'||activeWpCategory==='my-images';
  if(grid&&itemsWrap&&!itemsWrap.hidden){
   grid.replaceChildren();
   const items=WP_CATEGORIES[activeWpCategory]||[];
   for(const item of items){
    const btn=document.createElement('button');btn.type='button';btn.className='wp-item-card'+(item.id===src?' selected':'');
    btn.dataset.background=item.id;btn.setAttribute('aria-pressed',String(item.id===src));
    const bg=wallpaperBgValue(item.id);if(bg)btn.style.backgroundImage=bg;
    const lbl=document.createElement('span');lbl.className='wp-item-label';lbl.textContent=loc(item.n[0],item.n[1],item.n[2],item.n[3]);
    btn.append(lbl);grid.append(btn);
   }
  }
  const userList=$('wp-user-gallery-list'),bgPanel=document.querySelector('[data-category-panel="background"]');
  if(userList){
   userList.replaceChildren();
   const gallery=Array.isArray(state?.background?.gallery)?state.background.gallery:[];
   if(!gallery.length&&!state?.background?.custom){
    const p=document.createElement('p');p.className='widget-empty';p.style.gridColumn='1 / -1';p.textContent=bgPanel?.dataset.emptyGallery||'';userList.append(p);
   }
   for(const g of gallery){
    const card=document.createElement('div');card.className='wp-user-card'+(src===g.id?' selected':'');
    const sel=document.createElement('button');sel.type='button';sel.className='wp-user-select';sel.dataset.background=g.id;sel.setAttribute('aria-pressed',String(src===g.id));sel.title=g.name;
    const thumbSrc=$('dng-gallery-thumb-'+g.id)?.getAttribute('src')||'';
    if(thumbSrc){const img=document.createElement('img');img.src=thumbSrc;img.alt=g.name;sel.append(img);}
    const bar=document.createElement('div');bar.className='wp-user-bar';
    const nm=document.createElement('span');nm.className='wp-user-name';nm.textContent=g.name;
    const rep=document.createElement('button');rep.type='button';rep.dataset.galleryReplace=g.id;rep.textContent=bgPanel?.dataset.replaceLabel||'Replace';
    const rem=document.createElement('button');rem.type='button';rem.dataset.galleryRemove=g.id;rem.textContent='×';rem.setAttribute('aria-label',bgPanel?.dataset.removeLabel||'Remove');
    bar.append(nm,rep,rem);card.append(sel,bar);userList.append(card);
   }
  }
 }
 // Only a validated, re-encoded PNG from DaliNira's favicon cache; anything else shows the letter.
 const pngData=v=>typeof v==='string'&&v.length<=8192&&/^data:image\/png;base64,[A-Za-z0-9+/]+={0,2}$/.test(v);
 const initial=name=>(name||'?').charAt(0).toLocaleUpperCase(document.documentElement.lang||undefined);
 // Search suggestions: rows arrive as data from the fixed New Tab actor; this
 // code only shows them. Choosing or removing one is the actor's (by index).
 let suggestionRows=[],suggestionIndex=-1,suggestionTyped='',suggestionPreview=false,suggestionBlurTimer=0;
 function suggestionList(){let list=$('search-suggestions');if(!list&&$('search')){list=document.createElement('div');list.className='suggestion-list';list.id='search-suggestions';list.setAttribute('role','listbox');list.hidden=true;$('search').append(list);const q=$('query');q.setAttribute('role','combobox');q.setAttribute('aria-autocomplete','list');q.setAttribute('aria-controls','search-suggestions');q.setAttribute('aria-expanded','false');q.autocomplete='off';list.addEventListener('mousedown',()=>clearTimeout(suggestionBlurTimer));}return list;}
 function closeSuggestions(){const list=suggestionList(),q=$('query');if(list)list.hidden=true;if(q){q.setAttribute('aria-expanded','false');q.removeAttribute('aria-activedescendant');}suggestionIndex=-1;}
 function clearSuggestions(){suggestionRows=[];suggestionPreview=false;const list=suggestionList();if(list)list.replaceChildren();closeSuggestions();}
 function highlightSuggestion(index,preview=false){const list=suggestionList(),q=$('query');if(!list||!q)return;suggestionIndex=index;Array.from(list.children).forEach((row,i)=>row.setAttribute('aria-selected',String(i===index)));if(index<0){q.removeAttribute('aria-activedescendant');return;}q.setAttribute('aria-activedescendant','suggestion-'+index);list.children[index]?.scrollIntoView({block:'nearest'});if(!preview)return;const completion=String(suggestionRows[index]?.text||'').slice(0,256);if(completion.toLocaleLowerCase().startsWith(suggestionTyped.toLocaleLowerCase())){q.value=completion;q.setSelectionRange(suggestionTyped.length,completion.length);suggestionPreview=true;}}
 // As the shared page: pressing a row keeps the search field focused.
 function keepQueryFocus(e){if(e.button===0)e.preventDefault();}
 function showSuggestions(detail){
  const q=$('query'),list=suggestionList();
  if(!q||!list||!state||state.suggestions!==true||document.activeElement!==q||!detail||detail.query!==q.value||!Array.isArray(detail.rows)){clearSuggestions();return;}
  suggestionRows=detail.rows.slice(0,12);list.replaceChildren();suggestionIndex=-1;suggestionTyped=detail.query;suggestionPreview=false;
  suggestionRows.forEach((row,index)=>{
   const item=document.createElement('div');item.className='suggestion-row';item.id='suggestion-'+index;item.setAttribute('role','option');item.setAttribute('aria-selected','false');
   const button=document.createElement('button');button.type='button';button.className='suggestion-action';button.dataset.dngSuggestion=String(index);button.tabIndex=-1;button.addEventListener('pointerdown',keepQueryFocus);
   const icon=document.createElement('img');icon.alt='';const engineIcon=$('engine-current-icon')?.src||'';
   icon.src=!['remote','search','search-history'].includes(row.type)&&pngData(row.icon)?row.icon:engineIcon;
   const label=document.createElement('span');label.textContent=String(row.text||'');button.append(icon,label);item.addEventListener('mouseenter',()=>highlightSuggestion(index));item.append(button);
   if(row.removable===true){const remove=document.createElement('button');remove.type='button';remove.className='suggestion-remove';remove.dataset.dngSuggestionRemove=String(index);remove.tabIndex=-1;remove.addEventListener('pointerdown',keepQueryFocus);remove.title=state.removeLabel||'';remove.setAttribute('aria-label',remove.title);const svg=document.createElementNS('http://www.w3.org/2000/svg','svg');svg.setAttribute('viewBox','0 0 24 24');svg.setAttribute('aria-hidden','true');const path=document.createElementNS('http://www.w3.org/2000/svg','path');path.setAttribute('d','M6 6l12 12M18 6L6 18');svg.append(path);remove.append(svg);item.append(remove);}
   list.append(item);
  });
  list.hidden=!suggestionRows.length;q.setAttribute('aria-expanded',String(!!suggestionRows.length));
 }
 // As the shared page: the search field grows while it has focus, its engine
 // menu is open or it holds text.
 function updateSearchMode(){const q=$('query'),page=$('page');if(!q||!page)return;const menu=$('engine-menu');const picker=!!document.activeElement?.closest?.('.engine-picker');page.classList.toggle('search-focused',document.activeElement===q||picker||(menu&&!menu.hidden)||q.value.length>0);}
 function tick(){if(!state||!$('clock'))return;const p=state.visual;const date=new Date();const browserLocale=document.documentElement.lang||(navigator.languages&&navigator.languages[0])||navigator.language||'';const locale=/^(c|posix)$/i.test(browserLocale)?undefined:browserLocale.replace('_','-');const options={hour:'numeric',minute:'2-digit'};if(p.clockFormat==='12')options.hour12=true;else if(p.clockFormat==='24')options.hour12=false;let timeStr='';try{timeStr=date.toLocaleTimeString(locale,options);$('#clock').textContent=timeStr;$('#date').textContent=date.toLocaleDateString(locale,{weekday:'long',day:'numeric',month:'long'})}catch(_){timeStr=date.toLocaleTimeString(undefined,options);$('#clock').textContent=timeStr;$('#date').textContent=date.toLocaleDateString(undefined,{weekday:'long',day:'numeric',month:'long'})}document.querySelectorAll('.preview-time').forEach(el=>el.textContent=timeStr);const seconds=date.getSeconds(),minutes=date.getMinutes()+seconds/60,hours=(date.getHours()%12)+minutes/60;const sDeg=seconds*6,mDeg=minutes*6,hDeg=hours*30;document.querySelectorAll('.clock-hand.second, .mini-second, .modern-second').forEach(el=>el.style.transform='translateX(-50%) rotate('+sDeg+'deg)');document.querySelectorAll('.clock-hand.minute, .mini-minute, .modern-minute').forEach(el=>el.style.transform='translateX(-50%) rotate('+mDeg+'deg)');document.querySelectorAll('.clock-hand.hour, .mini-hour, .modern-hour').forEach(el=>el.style.transform='translateX(-50%) rotate('+hDeg+'deg)')}
 // A corner clock keeps its corner unless it would collide with the search
 // box, logo or a shortcut (within 12px), measured in its corner at full
 // size. It first shrinks (scale >= 0.5, anchored at its corner) just enough
 // to clear them; only if that is not enough does it join the flow above the
 // search box (.clock-inline). Run on viewport/clock size changes
 // (ResizeObserver, a window resize) and after every render; no timers.
 function fitCornerClock(){
  const w=$('clock-widget');if(!w)return;
  w.classList.remove('clock-inline');w.style.removeProperty('--clock-scale');
  const m=/position-(top|bottom)-(left|right)/.exec(w.className);if(w.hidden||!m){syncSideCardsOffset();return;}
  const gap=12,row=$('shortcut-list'),items=row&&!row.closest('[hidden]')?[...row.children]:[];
  const others=[$('search'),document.querySelector('.brand'),...items].filter(el=>el&&!el.hidden&&!el.closest('[hidden]'))
   .map(el=>el.getBoundingClientRect()).filter(r=>r.width&&r.height);
  const hits=a=>others.filter(r=>a.left<r.right+gap&&a.right>r.left-gap&&a.top<r.bottom+gap&&a.bottom>r.top-gap);
  const a=w.getBoundingClientRect(),hit=hits(a);if(!hit.length){syncSideCardsOffset();return;}
  // The scale that clears every colliding rect, horizontally or vertically.
  let scale=1;
  for(const r of hit){
   const h=(m[2]==='left'?r.left-gap-a.left:a.right-r.right-gap)/a.width;
   const v=(m[1]==='top'?r.top-gap-a.top:a.bottom-r.bottom-gap)/a.height;
   scale=Math.min(scale,Math.max(h,v));
  }
  scale=Math.floor(scale*100)/100;
  if(scale>=0.5){w.style.setProperty('--clock-scale',String(scale));if(!hits(w.getBoundingClientRect()).length){syncSideCardsOffset();return;}w.style.removeProperty('--clock-scale');}
  w.classList.add('clock-inline');
  syncSideCardsOffset();
 }
 function syncSideCardsOffset(){
  const cardsEl=$('cards'),w=$('clock-widget');
  if(!cardsEl)return;
  cardsEl.style.removeProperty('--cards-side-top');
  cardsEl.style.removeProperty('--cards-side-bottom');
  const side=cardsEl.classList.contains('pos-left')?'left':cardsEl.classList.contains('pos-right')?'right':'';
  if(!side||!w||w.hidden||w.classList.contains('clock-inline'))return;
  const m=/position-(top|bottom)-(left|right)/.exec(w.className);
  if(!m||m[2]!==side)return;
  const rect=w.getBoundingClientRect();
  if(!rect.width||!rect.height)return;
  if(m[1]==='top')cardsEl.style.setProperty('--cards-side-top',Math.max(84,Math.ceil(rect.bottom+18))+'px');
  else cardsEl.style.setProperty('--cards-side-bottom',Math.max(24,Math.ceil(window.innerHeight-rect.top+18))+'px');
 }
 window.addEventListener('resize',fitCornerClock);
 if(typeof ResizeObserver==='function'){const watch=new ResizeObserver(()=>fitCornerClock());watch.observe(document.documentElement);if($('clock-widget'))watch.observe($('clock-widget'));}
 function render(s){
  state=s;const v=s.visual;
  if(pendingShortcut&&s.items.some(item=>item.name===pendingShortcut.name&&new URL(item.url).href===pendingShortcut.url)){pendingShortcut=null;$('shortcut-overlay').hidden=true;}
  $('query').placeholder=s.placeholder;
  if($('engine'))$('engine').value=s.providerId;
  for(const radio of document.querySelectorAll('input[name="custom-engine"]'))radio.checked=radio.value===s.providerId;
  $('engine-current').title=s.providerLabel;
  $('engine-current-icon').alt=s.providerLabel;
  const menu=$('engine-menu');if(!icons.size)for(const b of menu.querySelectorAll('[data-engine]')){const img=b.querySelector('img');if(img?.src.startsWith('data:'))icons.set(b.dataset.engine,img.src);}menu.replaceChildren();
  for(const p of s.providers){const b=document.createElement('button');b.type='button';b.className='engine-option';b.dataset.engine=p.id;const label=document.createElement('span');label.className='engine-option-label';label.textContent=p.label;const logo=document.createElement('span');logo.className='engine-logo';const image=document.createElement('img');image.src=icons.get(p.id)||icons.get('DuckDuckGo')||'';image.alt=p.label;logo.append(image);b.append(logo,label);menu.append(b);}
  $('engine-current-icon').src=icons.get(s.providerId)||icons.get('DuckDuckGo')||'';
  if(dragSettleTimer){clearTimeout(dragSettleTimer);dragSettleTimer=0;dragWraps=[];dragRects=[];dragFromPos=-1;dragTargetPos=-1;}
  const list=$('shortcut-list');list.replaceChildren();
  const canReorderAll=s.source==='custom';
  s.items.forEach((item,idx)=>{const a=document.createElement('button');a.type='button';a.className='shortcut';a.dataset.dngItem=item.id;a.dataset.dngIndex=String(idx);const icon=document.createElement('span');icon.className='shortcut-icon';if(pngData(item.icon)){const image=document.createElement('img');image.alt='';image.draggable=false;image.referrerPolicy='no-referrer';image.onerror=()=>{image.remove();icon.textContent=initial(item.name);};image.src=item.icon;icon.append(image);}else icon.textContent=initial(item.name);const title=document.createElement('span');title.className='shortcut-name';title.textContent=item.name;a.append(icon,title);
   const wrap=document.createElement('div');wrap.className='shortcut-wrap';wrap.dataset.dngIndex=String(idx);wrap.dataset.dngItemId=item.id;
   if(canReorderAll||item.pinned===true){wrap.dataset.dngReorderable='true';}
   if(item.pinned===true){const pinDot=document.createElement('span');pinDot.className='shortcut-pin-dot';pinDot.setAttribute('aria-hidden','true');wrap.append(pinDot);}
   const more=document.createElement('button');more.type='button';more.className='shortcut-more';more.dataset.dngMore=item.id;more.dataset.dngIndex=String(idx);
   const dots=document.createElementNS('http://www.w3.org/2000/svg','svg');dots.setAttribute('viewBox','0 0 24 24');dots.setAttribute('aria-hidden','true');for(const y of [6,12,18]){const dot=document.createElementNS('http://www.w3.org/2000/svg','circle');dot.setAttribute('cx','12');dot.setAttribute('cy',String(y));dot.setAttribute('r','1.5');dots.append(dot);}more.append(dots);
   const options=$('shortcut-menu')?.dataset.optionsLabel||'';more.title=options;more.setAttribute('aria-label',options?options+' · '+item.name:item.name);more.setAttribute('aria-haspopup','menu');more.setAttribute('aria-expanded','false');
   wrap.append(a,more);list.append(wrap);});
  if(editing&&!s.items.some(i=>i.id===editing.id))closeShortcutMenu();
  const maxShortcuts=(v.shortcutRows===1?5:10);
  if(s.source==='custom'&&s.items.length<maxShortcuts){const add=document.createElement('button');add.type='button';add.className='shortcut shortcut-add';add.dataset.dngAdd='true';const badge=document.createElement('span');badge.className='shortcut-icon';badge.textContent='+';const label=document.createElement('span');label.className='shortcut-name';label.textContent=$('shortcut-dialog-title').textContent;add.append(badge,label);list.append(add);}
  for(const el of document.querySelectorAll('input[name="top-sites-source"]'))el.checked=el.value===s.source;
  for(const el of document.querySelectorAll('[data-shortcut-rows]')){const active=el.dataset.shortcutRows===String(v.shortcutRows||2);el.classList.toggle('active',active);el.setAttribute('aria-pressed',String(active));}
  if(v.resolvedAppTheme==='light'||v.resolvedAppTheme==='dark')document.documentElement.dataset.theme=v.resolvedAppTheme;
  if(v.appTheme==='system'||v.appTheme==='light'||v.appTheme==='dark')document.documentElement.dataset.appTheme=v.appTheme;
  for(const el of document.querySelectorAll('[data-app-theme]')){const active=el.dataset.appTheme===v.appTheme;el.classList.toggle('active',active);el.setAttribute('aria-pressed',String(active));}
  for(const el of document.querySelectorAll('[data-clock-style]')){el.setAttribute('aria-pressed',String(el.dataset.clockStyle===v.clockStyle));el.classList.toggle('active',el.dataset.clockStyle===v.clockStyle);}
  for(const el of document.querySelectorAll('[data-clock-position]')){el.setAttribute('aria-pressed',String(el.dataset.clockPosition===v.clockPosition));el.classList.toggle('active',el.dataset.clockPosition===v.clockPosition);}
  $('shortcuts').hidden=!v.shortcuts;
  document.body.classList.toggle('plain',v.theme==='plain');document.body.classList.toggle('background-hidden',!v.backgroundVisible);
  initCategoryPreviews();
  // User images are part of this document (inert data: images from native).
  const customImage=$('dng-custom-background')?.getAttribute('src')||'';const customSrc=s.background.custom&&customImage.startsWith('data:image/')?customImage:'';
  const galleryFullSrc=v.backgroundSource.startsWith('user-')?($('dng-gallery-full-'+v.backgroundSource)?.getAttribute('src')||$('dng-gallery-thumb-'+v.backgroundSource)?.getAttribute('src')||''):'';
  const isCustomColor=v.backgroundSource==='custom-color'&&/^#[0-9a-fA-F]{6}$/.test(v.customColor||'');
  const resolvedBgImage=!v.backgroundVisible||v.theme==='plain'?'none':v.backgroundSource==='custom'?(customSrc?'url("'+customSrc+'")':''):v.backgroundSource.startsWith('user-')?(galleryFullSrc.startsWith('data:image/')?'url("'+galleryFullSrc+'")':''):isCustomColor?'none':wallpaperBgValue(v.backgroundSource);
  document.body.style.backgroundImage=resolvedBgImage;
  document.body.style.backgroundColor=!v.backgroundVisible||v.theme==='plain'?'':isCustomColor?v.customColor:'';
  document.body.style.backgroundSize=v.backgroundFit==='contain'?'contain':v.backgroundFit==='center'?'auto':'cover';
  for(const el of document.querySelectorAll('[data-background-fit]')){const active=el.dataset.backgroundFit===(v.backgroundFit||'cover');el.classList.toggle('active',active);el.setAttribute('aria-pressed',String(active));}
  if($('custom-bg-color')&&/^#[0-9a-fA-F]{6}$/.test(v.customColor||''))$('custom-bg-color').value=v.customColor;
  if($('custom-background-card')){$('custom-background-card').hidden=!customSrc;if(customSrc&&$('custom-background-thumbnail').getAttribute('src')!==customSrc)$('custom-background-thumbnail').src=customSrc;}
  if($('background-upload'))$('background-upload').disabled=!s.background.allowed;
  if($('gallery-upload'))$('gallery-upload').disabled=!s.background.allowed;
  if($('background-remove')){$('background-remove').hidden=!s.background.custom;$('background-remove').disabled=!s.background.allowed;}
  if($('background-status'))$('background-status').textContent=s.background.status;
  const activeCat=categoryForWallpaper(v.backgroundSource);
  for(const tile of document.querySelectorAll('[data-wp-category]')){const on=v.backgroundVisible&&v.theme!=='plain'&&tile.dataset.wpCategory===activeCat;tile.classList.toggle('active',on);tile.setAttribute('aria-pressed',String(on));}
  renderThemeUI(s);
  renderWallpaperCategoryView(activeWpCategory);
  for(const el of document.querySelectorAll('[data-background]')){const on=el.dataset.background===v.backgroundSource;el.classList.toggle('selected',on);el.setAttribute('aria-pressed',String(on));}
  for(const el of document.querySelectorAll('[data-clock-format]')){const active=el.dataset.clockFormat===(v.clockFormat||'auto');el.classList.toggle('active',active);el.setAttribute('aria-pressed',String(active));}
  document.documentElement.style.setProperty('--overlay',String(v.dim/100));document.documentElement.style.setProperty('--frequent-panel-alpha',String(v.frequentPanelOpacity/100));document.documentElement.style.setProperty('--frequent-icon-alpha',String(v.frequentIconOpacity/100));
  $('clock-widget').hidden=!v.clock;$('date').hidden=!v.date;$('search').hidden=!v.searchVisible;
  $('clock-widget').className='clock-widget style-'+v.clockStyle+' position-'+v.clockPosition;
  fitCornerClock();
  const toggles={'background-toggle':'backgroundVisible','search-toggle':'searchVisible','clock-toggle':'clock','date-toggle':'date','shortcuts-toggle':'shortcuts','bookmarks-widget-toggle':'showBookmarksWidget','recent-widget-toggle':'showRecentWidget','sleeping-widget-toggle':'showSleepingWidget'};
  for(const [id,key] of Object.entries(toggles))if($(id))$(id).checked=v[key];
  for(const [id,key] of Object.entries({'dim':'dim','frequent-panel-opacity':'frequentPanelOpacity','frequent-icon-opacity':'frequentIconOpacity'}))if($(id))$(id).value=v[key];
  if($('dim-value'))$('dim-value').textContent=v.dim+'%';
  if($('frequent-panel-value'))$('frequent-panel-value').textContent=v.frequentPanelOpacity+'%';if($('frequent-icon-value'))$('frequent-icon-value').textContent=v.frequentIconOpacity+'%';
  // Modular widgets & statistics cards: counts and links from DaliNira's services.
  const activeWidgets=(v.showDownloadsCard?1:0)+(v.showBookmarksWidget?1:0)+(v.showRecentWidget?1:0)+(v.showSleepingWidget?1:0);
  const anyWidget=activeWidgets>0;
  const cardsEl=$('cards');
  cardsEl.hidden=!anyWidget;
  cardsEl.className='cards size-'+(v.widgetSize||'compact')+' pos-'+(v.widgetPosition||'bottom');
  syncSideCardsOffset();
  if($('cards-active-count'))$('cards-active-count').textContent=String(activeWidgets);
  for(const el of document.querySelectorAll('[data-widget-size]')){const active=el.dataset.widgetSize===(v.widgetSize||'compact');el.classList.toggle('active',active);el.setAttribute('aria-pressed',String(active));}
  for(const el of document.querySelectorAll('[data-widget-position]')){const active=el.dataset.widgetPosition===(v.widgetPosition||'bottom');el.classList.toggle('active',active);el.setAttribute('aria-pressed',String(active));}
  if($('downloads-card'))$('downloads-card').hidden=!v.showDownloadsCard;
  if($('downloads-card-value'))$('downloads-card-value').textContent=String(s.cards.downloads);
  if($('downloads-card-toggle'))$('downloads-card-toggle').checked=v.showDownloadsCard;
  if($('sleeping-widget'))$('sleeping-widget').hidden=!v.showSleepingWidget;
  if($('sleeping-widget-value'))$('sleeping-widget-value').textContent=String(s.widgets?.sleepingTabs||0);
  const renderWidgetLinks=(listId,widgetName,rows)=>{const ul=$(listId);if(!ul)return;ul.replaceChildren();if(!rows||!rows.length){const li=document.createElement('li');li.className='widget-empty';li.textContent=cardsEl?.dataset.emptyLabel||'';ul.append(li);return;}for(const r of rows){const li=document.createElement('li');const btn=document.createElement('button');btn.type='button';btn.className='widget-item-btn';btn.dataset.dngWidget=widgetName;btn.dataset.dngWidgetItem=r.id;let host='';try{host=new URL(r.url).hostname.replace(/^www\./,'');}catch(_){}const label=r.name||host;btn.title=label;const iconWrap=document.createElement('span');iconWrap.className='widget-item-icon';if(typeof r.icon==='string'&&r.icon.startsWith('data:image/png;base64,')){const img=document.createElement('img');img.className='widget-favicon';img.alt='';img.src=r.icon;iconWrap.append(img);}else{iconWrap.textContent=(host||r.name||'?')[0].toUpperCase();}const title=document.createElement('span');title.className='widget-item-title';title.textContent=label;btn.append(iconWrap,title);if(widgetName!=='recent'&&host){const meta=document.createElement('span');meta.className='widget-item-host';meta.textContent=host;btn.append(meta);}li.append(btn);ul.append(li);}};
  if($('bookmarks-widget')){$('bookmarks-widget').hidden=!v.showBookmarksWidget;if(v.showBookmarksWidget)renderWidgetLinks('bookmarks-widget-list','bookmarks',s.widgets?.bookmarks||[]);}
  const recentRows=s.widgets?.recent||[];
  if($('recent-widget')){$('recent-widget').hidden=!v.showRecentWidget;if(v.showRecentWidget)renderWidgetLinks('recent-widget-list','recent',recentRows);}
  if($('recent-widget-clear'))$('recent-widget-clear').disabled=!recentRows.length;
  if($('recent-widget-clear-drawer'))$('recent-widget-clear-drawer').disabled=!recentRows.length;
  const order=(v.widgetOrder||'downloads,bookmarks,recent,sleeping').split(',');
  const cardMap={downloads:$('downloads-card'),bookmarks:$('bookmarks-widget'),recent:$('recent-widget'),sleeping:$('sleeping-widget')};
  for(const key of order){if(cardMap[key]&&cardsEl)cardsEl.append(cardMap[key]);}
  for(const btn of document.querySelectorAll('[data-widget-move]')){const [wKey,dir]=btn.dataset.widgetMove.split(':');const pos=order.indexOf(wKey);btn.disabled=(dir==='up'&&pos<=0)||(dir==='down'&&pos>=order.length-1);}
  if($('suggestions-toggle')){$('suggestions-toggle').checked=s.suggestions===true;$('suggestions-toggle').disabled=s.suggestionsAllowed!==true;}
  if(s.suggestions!==true)clearSuggestions();
  updateSearchMode();
  for(const el of document.querySelectorAll('[data-theme]')){el.classList.toggle('active',el.dataset.theme===v.theme);el.setAttribute('aria-pressed',String(el.dataset.theme===v.theme));}
  tick();
 }
 document.addEventListener('DngNewTabState',e=>render(e.detail));
 document.addEventListener('DngNewTabSuggestions',e=>showSuggestions(e.detail));
 document.addEventListener('focusin',e=>{if(e.target?.id==='query')clearTimeout(suggestionBlurTimer);updateSearchMode();});
 document.addEventListener('focusout',e=>{setTimeout(updateSearchMode,0);if(e.target?.id==='query'){clearTimeout(suggestionBlurTimer);suggestionBlurTimer=setTimeout(()=>{const list=suggestionList();if(document.activeElement!==$('query')&&!(list&&list.matches(':hover')))closeSuggestions();},250);}});
 document.addEventListener('input',e=>{if(e.target?.id!=='query')return;updateSearchMode();suggestionPreview=false;suggestionTyped=e.target.value;if(state?.suggestions!==true||!e.target.value.trim())clearSuggestions();});
 document.addEventListener('change',e=>{if(e.target?.id==='suggestions-toggle'&&!e.target.checked)clearSuggestions();});
 document.addEventListener('input',e=>{const id=e.target?.id,value=Number(e.target?.value),root=document.documentElement.style;
  if(id==='dim'){root.setProperty('--overlay',String(value/100));if($('dim-value'))$('dim-value').textContent=value+'%';}
  if(id==='frequent-panel-opacity'){root.setProperty('--frequent-panel-alpha',String(value/100));if($('frequent-panel-value'))$('frequent-panel-value').textContent=value+'%';}
  if(id==='frequent-icon-opacity'){root.setProperty('--frequent-icon-alpha',String(value/100));if($('frequent-icon-value'))$('frequent-icon-value').textContent=value+'%';}
  if(['custom-theme-name','ct-accent','ct-accent2','ct-bg','ct-text','ct-card','ct-border','ct-grad1','ct-grad2'].includes(id))updateCustomBuilderPreview();});
 // The card options menu: next to its button, reachable and closable with keys.
 let menuAnchor=null;
 function closeShortcutMenu(restoreFocus=false){const menu=$('shortcut-menu');if(menu)menu.hidden=true;if(menuAnchor){menuAnchor.setAttribute('aria-expanded','false');if(restoreFocus&&document.contains(menuAnchor))menuAnchor.focus();}menuAnchor=null;}
 function openShortcutMenu(anchor){
  const menu=$('shortcut-menu'),pin=$('shortcut-menu-pin'),moveL=$('shortcut-menu-move-left'),moveR=$('shortcut-menu-move-right'),edit=$('shortcut-menu-edit'),remove=$('shortcut-menu-remove');if(!menu||!editing)return;
  closeShortcutMenu();menuAnchor=anchor;anchor.setAttribute('aria-expanded','true');
  const idx=state.items.findIndex(i=>i.id===editing.id);
  const canReorder=state.source==='custom'||editing.pinned===true;
  if(pin){pin.hidden=state.source==='custom';pin.textContent=editing.pinned===true?(menu.dataset.unpinLabel||''):(menu.dataset.pinLabel||'');}
  if(moveL)moveL.hidden=!canReorder||idx<=0;
  if(moveR){const maxIdx=state.source==='custom'?state.items.length-1:(state.items.filter(i=>i.pinned===true).length-1);moveR.hidden=!canReorder||idx<0||idx>=maxIdx;}
  edit.hidden=state.source!=='custom';  // other sources have nothing to edit here
  remove.setAttribute('aria-label',(menu.dataset.removeLabel||'%1').replace('%1',editing.name||menu.dataset.siteFallback||''));
  menu.hidden=false;const rect=anchor.getBoundingClientRect();
  menu.style.left=Math.max(8,Math.min(innerWidth-menu.offsetWidth-8,rect.right-menu.offsetWidth))+'px';
  menu.style.top=Math.max(8,Math.min(innerHeight-menu.offsetHeight-8,rect.bottom+4))+'px';
  const firstVisible=[pin,moveL,moveR,edit,remove].find(el=>el&&!el.hidden);
  if(firstVisible)firstVisible.focus();
 }
 let dragWrap=null,dragWraps=[],dragRects=[],dragFromPos=-1,dragTargetPos=-1,dragStartX=0,dragStartY=0,dragActive=false,dragSettleTimer=0;
 function resetAllShortcutTransforms(){
  clearTimeout(dragSettleTimer);dragSettleTimer=0;
  document.body.classList.remove('shortcut-dragging');
  for(const el of document.querySelectorAll('.shortcut-wrap')){
   el.classList.remove('dragging');
   el.style.removeProperty('--drag-x');
   el.style.removeProperty('--drag-y');
   el.style.removeProperty('transform');
  }
  dragWrap=null;dragWraps=[];dragRects=[];dragFromPos=-1;dragTargetPos=-1;dragActive=false;
 }
 function applySiblingShifts(targetPos){
  if(targetPos===dragTargetPos)return;
  dragTargetPos=targetPos;
  for(let i=0;i<dragWraps.length;i++){
   if(i===dragFromPos)continue;
   let dest=i;
   if(dragFromPos<targetPos&&i>dragFromPos&&i<=targetPos)dest=i-1;
   else if(dragFromPos>targetPos&&i>=targetPos&&i<dragFromPos)dest=i+1;
   const dx=dragRects[dest].left-dragRects[i].left;
   const dy=dragRects[dest].top-dragRects[i].top;
   dragWraps[i].style.transform=(dx||dy)?('translate3d('+dx+'px,'+dy+'px,0)'):'';
  }
 }
 document.addEventListener('pointerdown',e=>{
  const el=e.target?.nodeType===1?e.target:e.target?.parentElement;
  if(!el?.closest?.('#shortcut-menu,.shortcut-more'))closeShortcutMenu();
  if(e.button!==0)return;
  const wrap=el?.closest?.('.shortcut-wrap[data-dng-reorderable="true"]');
  if(!wrap||el?.closest?.('.shortcut-more'))return;
  if(dragSettleTimer)resetAllShortcutTransforms();
  dragWraps=[...document.querySelectorAll('.shortcut-wrap[data-dng-reorderable="true"]')];
  dragFromPos=dragWraps.indexOf(wrap);
  if(dragFromPos<0)return;
  dragRects=dragWraps.map(w=>{const r=w.getBoundingClientRect();return {left:r.left,top:r.top,cx:r.left+r.width/2,cy:r.top+r.height/2};});
  dragWrap=wrap;dragTargetPos=dragFromPos;dragStartX=e.clientX;dragStartY=e.clientY;dragActive=false;
 });
 document.addEventListener('pointermove',e=>{
  if(!dragWrap)return;
  const dx=e.clientX-dragStartX,dy=e.clientY-dragStartY;
  if(!dragActive&&Math.hypot(dx,dy)>6){
   dragActive=true;dragWrap.classList.add('dragging');document.body.classList.add('shortcut-dragging');
  }
  if(!dragActive)return;
  dragWrap.style.setProperty('--drag-x',dx+'px');
  dragWrap.style.setProperty('--drag-y',dy+'px');
  const curX=dragRects[dragFromPos].cx+dx,curY=dragRects[dragFromPos].cy+dy;
  let bestPos=dragFromPos,bestDist=Infinity;
  for(let i=0;i<dragRects.length;i++){
   const d=Math.hypot(curX-dragRects[i].cx,curY-dragRects[i].cy);
   if(d<bestDist){bestDist=d;bestPos=i;}
  }
  applySiblingShifts(bestPos);
 });
 document.addEventListener('pointerup',()=>{
  if(!dragWrap)return;
  if(dragActive&&dragTargetPos>=0&&dragTargetPos!==dragFromPos){
   const movedWrap=dragWrap;
   const dx=dragRects[dragTargetPos].left-dragRects[dragFromPos].left;
   const dy=dragRects[dragTargetPos].top-dragRects[dragFromPos].top;
   movedWrap.classList.remove('dragging');
   movedWrap.style.removeProperty('--drag-x');
   movedWrap.style.removeProperty('--drag-y');
   movedWrap.style.transform='translate3d('+dx+'px,'+dy+'px,0)';
   document.body.classList.remove('shortcut-dragging');
   dragWrap=null;dragActive=false;
   dragSettleTimer=setTimeout(resetAllShortcutTransforms,380);
  }else{
   resetAllShortcutTransforms();
  }
 });
 document.addEventListener('pointercancel',()=>resetAllShortcutTransforms());
 document.addEventListener('dragstart',e=>{if(e.target?.closest?.('.shortcut-wrap'))e.preventDefault();});
 document.addEventListener('keydown',e=>{const menu=$('shortcut-menu');if(!menu||menu.hidden||!menu.contains(e.target))return;
  const items=[...menu.querySelectorAll('button')].filter(b=>!b.hidden);
  if(e.key==='ArrowDown'||e.key==='ArrowUp'){e.preventDefault();const i=items.indexOf(e.target);items[(i+(e.key==='ArrowDown'?1:-1)+items.length)%items.length]?.focus();}
  else if(e.key==='Escape'){e.stopPropagation();closeShortcutMenu(true);}else if(e.key==='Tab')closeShortcutMenu();},true);
 function validateShortcut(){let valid=false;try{const u=new URL($('shortcut-url').value.includes('://')?$('shortcut-url').value:'https://'+$('shortcut-url').value);valid=['https:','http:'].includes(u.protocol)&&!!u.hostname&&!u.username&&!u.password;}catch(e){}$('shortcut-save').disabled=!valid||!$('shortcut-name').value.trim();}
 document.addEventListener('input',e=>{if(e.target.id==='shortcut-name'||e.target.id==='shortcut-url')validateShortcut();});
 function submittedShortcut(){try{pendingShortcut={name:$('shortcut-name').value.trim(),url:new URL($('shortcut-url').value.includes('://')?$('shortcut-url').value:'https://'+$('shortcut-url').value).href};}catch(e){pendingShortcut=null;}}
 document.addEventListener('submit',e=>{e.preventDefault();if(e.target.id==='shortcut-form')submittedShortcut();});
 function showCustomizeSubpanel(name){
  const main=$('customize-main-view'),subWrap=$('customize-subpanel-view'),backBtn=$('customize-back-btn'),titleEl=$('customization-title');
  if(!main||!subWrap)return;
  if(!name||name==='main'){
   main.hidden=false;subWrap.hidden=true;
   if(backBtn)backBtn.hidden=true;
   if(titleEl&&titleEl.dataset.defaultTitle)titleEl.textContent=titleEl.dataset.defaultTitle;
   for(const p of document.querySelectorAll('[data-category-panel]'))p.hidden=true;
   return;
  }
  main.hidden=true;subWrap.hidden=false;
  if(backBtn)backBtn.hidden=false;
  let subTitle='';
  for(const p of document.querySelectorAll('[data-category-panel]')){
   const match=p.dataset.categoryPanel===name;
   p.hidden=!match;
   if(match&&p.dataset.panelTitle)subTitle=p.dataset.panelTitle;
  }
  if(titleEl&&subTitle)titleEl.textContent=subTitle;
  const mc=document.querySelector('.modal-content');if(mc)mc.scrollTop=0;
  if(name==='background')requestAnimationFrame(()=>scrollActiveWpTabIntoView(false));
 }
 ($('wp-category-tabs'))?.addEventListener('scroll',updateWpTabScrollButtons,{passive:true});
 ($('wp-category-tabs'))?.addEventListener('wheel',e=>{
  const tabs=$('wp-category-tabs');
  if(!tabs||tabs.scrollWidth<=tabs.clientWidth)return;
  if(Math.abs(e.deltaY)>Math.abs(e.deltaX)){e.preventDefault();tabs.scrollLeft+=e.deltaY;updateWpTabScrollButtons();}
 },{passive:false});
 document.addEventListener('click',e=>{
  if(e.target.id==='customization-overlay'){e.target.hidden=true;document.body.classList.remove('customization-open');showCustomizeSubpanel('main');}
  if(e.target.id==='shortcut-overlay'){e.target.hidden=true;pendingShortcut=null;}
  const b=e.target.closest('button');if(!b)return;
  if(b.id==='wp-tabs-prev'||b.id==='wp-tabs-next'){
   const tabs=$('wp-category-tabs');
   if(tabs){const step=Math.max(120,Math.round(tabs.clientWidth*0.65));tabs.scrollBy({left:b.id==='wp-tabs-prev'?-step:step,behavior:'smooth'});setTimeout(updateWpTabScrollButtons,260);}
   return;
  }
  if(b.id==='customize'){showCustomizeSubpanel('main');document.body.classList.add('customization-open');$('customization-overlay').hidden=false;}
  if(b.id==='customization-close'||b.id==='newtab-open-home-settings'){document.body.classList.remove('customization-open');$('customization-overlay').hidden=true;showCustomizeSubpanel('main');}
  if(b.id==='customize-back-btn'){showCustomizeSubpanel('main');return;}
  if(b.dataset.wpCategory){renderWallpaperCategoryView(b.dataset.wpCategory,false);showCustomizeSubpanel('background');return;}
  if(b.dataset.wpTab){renderWallpaperCategoryView(b.dataset.wpTab,true);return;}
  if(b.id==='toggle-custom-theme-builder'){
   const box=$('custom-theme-builder');
   if(box){box.hidden=!box.hidden;if(!box.hidden){if($('custom-theme-id'))$('custom-theme-id').value='';if($('custom-theme-name')){$('custom-theme-name').value='';$('custom-theme-name').focus();}updateCustomBuilderPreview();}}
   return;
  }
  if(b.id==='custom-theme-cancel'){if($('custom-theme-builder'))$('custom-theme-builder').hidden=true;if(state)renderThemeUI(state);return;}
  if(b.id==='custom-theme-save'){if(($('custom-theme-name')?.value||'').trim()&&$('custom-theme-builder'))$('custom-theme-builder').hidden=true;return;}
  if(b.dataset.customThemeEdit){
   const ct=(state?.themes?.custom||[]).find(x=>x.id===b.dataset.customThemeEdit);
   if(ct&&$('custom-theme-builder')){
    $('custom-theme-builder').hidden=false;
    $('custom-theme-id').value=ct.id;$('custom-theme-name').value=ct.name;
    $('ct-accent').value=ct.accent;$('ct-accent2').value=ct.accentSecondary;
    $('ct-bg').value=ct.background;$('ct-text').value=ct.text;
    $('ct-card').value=ct.card;$('ct-border').value=ct.border;
    $('ct-grad1').value=ct.gradientStart;$('ct-grad2').value=ct.gradientEnd;
    updateCustomBuilderPreview();$('custom-theme-name').focus();
   }
   return;
  }
  if(b.dataset.category){if(b.dataset.category==='background')renderWallpaperCategoryView(categoryForWallpaper(state?.visual?.backgroundSource||'builtin'));showCustomizeSubpanel(b.dataset.category);return;}
  if(b.id==='engine-current')$('engine-menu').hidden=!$('engine-menu').hidden;
  if(b.dataset.engine)$('engine-menu').hidden=true;
  if(b.dataset.dngSuggestionRemove){const removed=suggestionRows[Number(b.dataset.dngSuggestionRemove)];$('query').focus();if(removed)showSuggestions({query:$('query').value,rows:suggestionRows.filter(row=>row!==removed)});}
  if(b.dataset.dngSuggestion)closeSuggestions();
  updateSearchMode();
  if(b.dataset.dngMore){if(menuAnchor===b){closeShortcutMenu(true);return;}editing=state.items.find(i=>i.id===b.dataset.dngMore)||null;openShortcutMenu(b);}
  if(b.dataset.dngAdd||b.id==='shortcut-menu-edit'){
   if(b.dataset.dngAdd)editing=null;
   $('shortcut-name').value=editing?.name||'';$('shortcut-url').value=editing?.url||'';$('shortcut-overlay').hidden=false;closeShortcutMenu();$('shortcut-name').focus();validateShortcut();
  }
  if(b.id==='shortcut-menu-remove'||b.id==='shortcut-menu-pin'||b.id==='shortcut-menu-move-left'||b.id==='shortcut-menu-move-right')closeShortcutMenu();
  if(b.id==='shortcut-save'&&!b.disabled)submittedShortcut();
  if(b.id==='shortcut-cancel'){pendingShortcut=null;$('shortcut-overlay').hidden=true;}
 });
 document.addEventListener('keydown',e=>{
  if(e.target?.id==='query'){const list=suggestionList();if(e.key==='Escape'){if(suggestionPreview){e.target.value=suggestionTyped;e.target.setSelectionRange(e.target.value.length,e.target.value.length);suggestionPreview=false;}closeSuggestions();}
   else if(list&&!list.hidden&&(e.key==='ArrowDown'||e.key==='ArrowUp')&&suggestionRows.length){e.preventDefault();const delta=e.key==='ArrowDown'?1:-1;highlightSuggestion((suggestionIndex+delta+suggestionRows.length)%suggestionRows.length,true);}}if(e.key==='Enter'&&['shortcut-name','shortcut-url'].includes(e.target.id)&&!$('shortcut-save').disabled)submittedShortcut();if(e.key==='Escape'){pendingShortcut=null;if($('shortcut-overlay'))$('shortcut-overlay').hidden=true;if($('shortcut-menu'))$('shortcut-menu').hidden=true;if($('customization-overlay')){$('customization-overlay').hidden=true;showCustomizeSubpanel('main');}if($('engine-menu'))$('engine-menu').hidden=true;document.body.classList.remove('customization-open');}});
 setInterval(tick,1000);
})();
