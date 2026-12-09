# 01 — خريطة التثبيت

## 1. بيانات الحزمة (من `AMT\application.xml`)

| المفتاح | القيمة |
|---|---|
| `SAPCode` | `PPRO` |
| `ProductVersion` | `25.1` |
| `adobeCode` | `{PPRO-25.1-64-ADBEADBEADBEADBEADBEADB}` |
| `LEID` | `V7{}PremierePro-25-Win-GM` |
| `BridgeTalkCode` | `/adobe/bridgetalk/premierepro-25.0` |
| `Specifier` | `premierepro-25.0` |
| `SupportsESTK` | `true` (يدعم ExtendScript Toolkit) |
| `OMVDictionary` | `dynamic` |
| `WindowClassName` | `Premiere Pro` |
| `InstallDate` | 1790961772 (Unix) |
| `installedLanguages` | `en_AE` |

`AMT/` = Adobe Application Manager metadata: ملف التكوين الذي يقرأه مثبّت/مُحدِّث
Adobe ليعرف هوية المنتج ونقطة اتصال BridgeTalk.

## 2. المجلدات الرئيسية ووظائفها

| المجلد | الملفات | MB | الوظيفة المستنتجة |
|---|---:|---:|---|
| `PlugIns` | 1,405 | 522.3 | كل الإضافات: 477 ‎.aex‎، 73 ‎.prm‎، إضافات Photoshop وmocha وVST3 |
| `OpenColorIO-Configs` | 100 | 429.8 | تكوينات ACES 1.2 وLUTs ‎.spi1d‎/‎.spi3d‎ |
| `CEPHtmlEngine` | 121 | 272.8 | CEF 99.2.15 (Chromium 99) لتشغيل لوحات CEP |
| `LocalizedPresets` | 30 | 237.7 | قوالب/إعدادات مترجمة |
| `Essential Graphics` | 78 | 214.4 | قوالب Motion Graphics ‎.mogrt‎ |
| `CEP` | 1,190 | 176.3 | إضافات CSXS/CEP (Frame.io، Design Libraries، Learning Panel...) |
| `MLModels` | 33 | 128.4 | 57 نموذج ‎.mlem‎ + `model_metadata.json` |
| `PTX` | 3,302 | 113.4 | نوى تظليل CUDA/HLSL/OpenCL لـ Mercury |
| `Lumetri` | 234 | 85.7 | ألوان/LUTs/إعدادات Lumetri |
| `Dictionaries` | 65 | 64.2 | قواميس التدقيق والنسخ |
| `UXP` | 599 | 47.7 | 9 إضافات UXP (Home, Copilot, Export Queue...) |
| `MediaIO` | 535 | 34.0 | إعدادات مستورد/مصدّر (‎.epr‎ بأسماء 4CC) |
| `dvaaudiofilters` | 84 | 30.0 | فلاتر صوت DVA |
| `Settings` | 1,912 | 26.7 | تهيئة، قوالب، EveScripts، تعريفات XMP، `premierepro-25.jsx` |
| `RuntimeInstallers` | 2 | 21.0 | مثبّتات VC++/DirectX المضمّنة |
| `xml` | 20 | 10.0 | تخطيطات مساحات العمل (‎*WORKSPACELAYOUT.xml‎) |
| `CanonLUTs` | 42 | 8.6 | LUTs خاصة بكاميرات Canon |
| `typesupport` | 235 | 12.7 | خرائط ترميز وخطوط (FntNames.db) |
| `zstring` | 19 | ~0 | سلاسل مترجمة لـ18 لغة |
| `FirstMile` | 33 | 0.2 | سكربتات JS لشاشة الترحيب/الدروس |
| `EveScripts` | 4 | ~0 | واجهات حوار بصيغة Eve |
| `TemplateProjects` | 30 | 2.0 | مشاريع قوالب ‎.prproj‎ (6 لغات × 5) |

## 3. توزيع الامتدادات (أعلى 20)

| الامتداد | العدد | الدلالة |
|---|---:|---|
| `.png` / `.svg` | 4,458 / 1,610 | أيقونات الواجهة والرسوم |
| `.epr` | 994 | إعدادات تصدير/استيراد (XML) |
| `.cso` | 836 | كائنات تظليل مُجمَّعة |
| `.sig` / `.bo` | 830 / 830 | توقيع/ربط مخازن التظليل |
| `.js` | 561 | سكربتات CEP/UXP/FirstMile |
| `.dll` | 530 | وحدات أصلية |
| `.qml` | 491 | واجهة mocha (Qt Quick) |
| `.aex` | 477 | مؤثرات After Effects |
| `.eve` | 449 | لغة واجهات DVA |
| `.json` | 430 | manifests وإعدادات |
| `.sqpreset` | 392 | إعدادات تسلسل |
| `.clz` | 271 | OpenCL binaries (ZIP) |
| `.ptx` | 267 | CUDA PTX |
| `.html` | 136 | لوحات CEP/UXP |
| `.ts` | 128 | TypeScript (أدوات UXP) |
| `.itx` | 117 | قوالب/ترجمة |
| `.mogrt` | 77 | قوالب Motion Graphics |
| `.prm` | 73 | إضافات Premiere |
| `.spi1d` | 63 | LUTs أحادية البعد |
| `.aex`+`.8BX/.8BF/.8BI` | 477 + 6 | إضافات AE/Photoshop |

## 4. الملفات التنفيذية

| الملف | الحجم | الدور |
|---|---:|---|
| `Adobe Premiere Pro.exe` | 7.6 MB | المُشغّل الرئيسي (رقيق: 14 استيراداً) |
| `PProHeadless.exe` | 214 KB | وضع بلا واجهة (ترميز/معالجة دفعية) |
| `dynamiclinkmanager.exe` | 641 KB | منسّق Dynamic Link مع After Effects/Audition |
| `dvaapprelauncher.exe` | 48 KB | إعادة تشغيل/تحديث التطبيق |
| `CRWindowsClientService.exe` | 362 KB | خدمة تقارير الأعطال |
| `crashpad_handler.exe` | 843 KB | جامع أعطال Crashpad |
| `dvaaudiofilterscan.exe` | 168 KB | فاحص إضافات الصوت |
| `GPUSniffer.exe` | 118 KB | استكشاف قدرات GPU |
| `ImporterREDServer.exe` | 144 KB | خادم فك ترميز RED |
| `TeamProjectsLocalHub.exe` | 7.9 MB | مزامنة Team Projects محلياً |
| `CEPHtmlEngine\CEPHtmlEngine.exe` | — | مضيف CEF للوحات CEP |

## 5. ملاحظات على الأصول

- **التعريب/التوطين**: `zstring/` يحوي 18 لغة (`en_US`, `de_DE`, `fr_FR`, `ja_JP`,
  `zh_CN`, `ko_KR`...)، بينما `LocalizedPresets/` و`TemplateProjects/` تغطي ست
  لغات فقط. هذا يفسّر وجود `installedLanguages: en_AE` مع دعم كامل للترجمة.
- **OpenColorIO**: تكوين ACES 1.2 كامل (كاميرات/شاشات/تحويلات) — يوضح أن إدارة
  الألوان مبنية على OCIO وليس محركاً مغلقاً بالكامل.
- **PTX**: 3,302 ملفاً موزعة على `CUDA` (267)، `CL` (271)، `HLSL` (268 مجلد
  ‎.csod‎ يضم 830 ‎.bo/.sig‎ + 836 ‎.cso‎).
- **CEPHtmlEngine**: CEF 99 قديم نسبياً (2022) — نقطة اهتمام أمني عند تشغيل
  لوحات CEP خارجية.
