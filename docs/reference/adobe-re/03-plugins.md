# 03 — نظام الإضافات (Plugin Architecture)

![plugin abi](diagrams/plugin_abi.svg)

## 1. الفكرة العامة

Premiere لا يستخدم واجهة إضافات واحدة، بل **أربع عائلات ABI** متجاورة:

| العائلة | الامتداد | المضيف | نقطة الدخول |
|---|---|---|---|
| إضافات Premiere الأصلية | `.prm` | `prm.dll` + `ImporterHost`/`ExporterHost`/`TransmitHost`/`PlayerHost` | `xImportEntry`, `xSDKExport`, `xTransmitEntry`, `xPlayEntry`, `xRendererEntry`, `xProjectConverterEntry` |
| إضافات After Effects | `.aex` | `PF.dll` (Plug-in Framework) داخل Premiere | `EffectMain`, `EffectMainExtra`, `EffectMainExtra2`, `FilterMain`, `MainEntry`, `xGPUFilterEntry` |
| إضافات Photoshop | `.8BX`, `.8BF`, `.8BI` | `(AfterEffectsLib)\(AdobePSL)` | آلية Photoshop plug-in |
| صوتي | `.vst3` | `AudioFilterHost`/`dvaaudiopluginhost` | `InitDll`/`GetPluginFactory` (VST3) |

كل الثنائيات الـ557 مصنّفة في `artifacts/plugins.csv` (الاسم، النوع، نقاط
الدخول، الحجم، تاريخ البناء، الوصف).

## 2. توزيع نقاط الدخول

| نقطة الدخول | العدد | المعنى العملي |
|---|---:|---|
| `PluginDataEntryFunction` | 393 | دالة بيانات وصفية (الاسم، المعاملات، المنصات) تُستدعى قبل التحميل |
| `PluginDataEntryFunction2` | 76 | نسخة ABI أحدث (AE 2024/2025) |
| `EffectMainExtra` | 151 | نقطة دخول مؤثر AE «الحديثة» (تُمرَّر إليها بنية `PF_InData`) |
| `EffectMain` | 149 | نقطة الدخول الكلاسيكية لمؤثر AE |
| `EffectMainExtra2` | 15 | ABI 2025 (دعم GPU/معاملات موسّعة) |
| `FilterMain` | 120 | فلتر فيديو أصلي في Premiere (غير AE) |
| `MainEntry` | 76 | نقطة دخول عامة لبعض إضافات AE/الوسائط |
| `xGPUFilterEntry` | 52 | تنفيذ الفلتر على GPU (Mercury) |
| `xImportEntry` | 39 | مستورد وسائط |
| `xSDKExport` | 23 | مُصدِّر وسائط |
| `xTransmitEntry` | 6 | إخراج إلى شاشة/بث (FullScreen, SRT, Scopes...) |
| `xProjectConverterEntry` | 5 | تحويل مشاريع (AAF، FCPXML، OTIO، IMF) |
| `xProjectConverterEntryWithAAFSupport` | 1 | تحويل مع دعم AAF (FCPX) |
| `xPlayEntry` / `xRendererEntry` | 1 / 1 | `PlayerMediaCore.prm` |

> ملاحظة مهمة: **لا توجد موارد `PiPL`** في أي من الإضافات الـ477. الجيل الحالي
> من AE SDK يستبدل PiPL بدالة `PluginDataEntryFunction` + سجل داخلي؛ لذلك أي
> أداة قديمة تقرأ PiPL ستفشل مع إصدار 2025.

## 3. المستوردون (39)

`ImporterAIDE`, `ImporterAIEPS`, `ImporterAIFF`, `ImporterARRIRAW`, `ImporterAVI`,
`ImporterBarsAndTone`, `ImporterBlackMatte`, `ImporterCaptioning`,
`ImporterColorMatte`, `ImporterDPX`, `ImporterDirectShow`, `ImporterF65`,
`ImporterFFMPEG`, `ImporterFastMPEG`, `ImporterGraphics`, `ImporterJPEG`,
`ImporterLeader`, `ImporterLumetri`, `ImporterMP3`, `ImporterMP4`,
`ImporterMPEG`, `ImporterMXF`, `ImporterMultiStill`, `ImporterPNG`,
`ImporterPhotoshopProxy`, `ImporterQuickTime`, `ImporterRED`, `ImporterSVG`,
`ImporterSensorManager`, `ImporterSyntheticCaption`, `ImporterSyntheticTranscript`,
`ImporterTarga`, `ImporterTiff`, `ImporterTransparentMatte`, `ImporterWave`,
`ImporterWindowsMedia`, `ImporterXDCAMEX`, `ImporterFrameGen` (اختباري).

## 4. المصدّرون (23)

`ExporterAIFF`, `AVI`, `BMP`, `DPX`, `GIF`, `GIFStill`, `JPEG`, `MP3`, `MPEG2`,
`MPEG4`, `MPEGPreview`, `MXF`, `P2`, `PNG`, `QuickTimeHost`, `TIFF`, `Targa`,
`Uncompressed`, `Wave`, `WindowsMedia`, `XDCAMHD`, `Wraptor` (تغليف)،
و`OpenEXR` (يصدّر أيضاً عبر `xImportEntry`).

`ExporterHost` + `ExportSettings` + `EncoderHost` هي الطبقة التي تترجم إعداد
`.epr` إلى استدعاءات المُصدِّر.

## 5. محوّلات المشاريع (Project Converters)

| الإضافة | نقاط الدخول |
|---|---|
| `AAF.prm` | `xProjectConverterEntry` |
| `ALEProjectConverter.prm` | `xProjectConverterEntry` |
| `FCPXProjectConverter.prm` | `xProjectConverterEntry` + `xProjectConverterEntryWithAAFSupport` + `importFCPXML` |
| `IMFProjectConverter.prm` | `xProjectConverterEntry` |
| `OTIOProjectConverter.prm` | `xProjectConverterEntry` |

## 6. إضافات AE: البنية الداخلية

- 477 ملفاً، أغلبها في `PlugIns/(AfterEffectsLib)/Effects` و`PlugIns/Common`.
- الملفات تصدّر رموز C++ كثيرة (mangled) إضافة إلى نقطة الدخول، لأن كل إضافة
  تُضمِّن نسخة من مكتبة `AIF` (Adobe Image Foundation) — وهذا سبب حجمها الكبير
  (مثال: `3D Camera Tracker.aex` = 1.99 MB).
- `PlugIns/(AfterEffectsLib)/Required` يحوي `Advanced3D.aex`, `Puppet.aex`,
  `Standard3D.aex` — تُحمَّل دائماً.
- `mochaAE` حزمة كاملة (Qt5 + OpenCV 4.5.5 + OpenEXR + Alembic) داخل
  `MochaAE.bundle` — إضافة ثقيلة بعملية منفصلة (`mocha4ae_adobe.exe`).
- `PresetEffects.xml` (109 تعريف `<Effect`) يصف «المؤثرات الكاذبة» التي تُبنى
  داخل المشروع (Transform, Opacity, Motion...) ومعاملاتها.

## 7. المضيفون (Hosts) وكيف يجدون الإضافات

| المضيف | الحجم | التصديرات | الوظيفة |
|---|---:|---:|---|
| `ImporterHost.dll` | 4.3 MB | 650 | إدارة دورة حياة المستوردين |
| `ExporterHost.dll` | 2.0 MB | 45 | إدارة المصدّرين |
| `VideoFilterHost.dll` | 4.3 MB | — | تشغيل فلاتر الفيديو |
| `AudioFilterHost.dll` | 408 KB | — | تشغيل فلاتر الصوت |
| `dvaaudiopluginhost.dll` | 418 KB | — | استضافة VST3 |
| `TransmitHost.dll` | 1.1 MB | — | إخراج/بث |
| `PlayerHost.dll` | 1.6 MB | — | تشغيل MediaCore |

آلية الاكتشاف: `prm.dll` يفحص `PlugIns/` (`Common`, `(AfterEffectsLib)`,
`ControlSurface`, `Testing`, `XMPFiles`) ويسجّل كل ملف يصدّر نقطة الدخول
المتوقعة، ثم يستدعي `PluginDataEntryFunction` لقراءة البيانات الوصفية قبل
التحميل الفعلي. الدليل: وجود `PluginDataEntryFunction` في 393 ملفاً بلا أي
PiPL، ووجودها أيضاً في إضافات AE.

## 8. MediaIO

`MediaIO/systempresets/` يحوي مجلدات بأسماء سداسية تمثل 4CC (مثل
`3F3F3F3F_41494646` = `????AIFF`)، وكل مجلد يضم إعدادات `.epr` جاهزة
(مثال: `AIFF 48kHz.epr`). أي أن MediaIO في هذا الإصدار هو **طبقة إعدادات
واستيراد/تصدير مبنية على `.epr`** وليست وحدات DLL مستقلة.

## 9. إضافات Photoshop وVST3

- `PlugIns/(AfterEffectsLib)/(AdobePSL)/extensions/`: `FastCore.8BX`,
  `HalideBottlenecks.8BX`, `MMXCore.8BX`, `MultiProcessor Support.8BX` — تسريع
  معالجة الصور بأسلوب Photoshop.
- `PlugIns/Common/VST3/Radar.vst3` — الإضافة الصوتية الوحيدة من نوع VST3
  (مرشّح Radar من iZotope المضمَّن).

## 10. خريطة عملية لبناء إضافة

**مستورد:** DLL يصدّر `xImportEntry`، يقرأ `ImporterHost` بيانات الملف عبر
واجهات `imImporter`، ويعيد `imFileInfo` + `imSource`. الإعدادات تُقرأ من
`.epr` المرافق.

**مُصدِّر:** DLL يصدّر `xSDKExport`، ويستقبل `exExporterInfoRec`؛ الخيارات
تُوصَف عبر `ExporterParam` في `.epr`، والتنفيذ يمر عبر `EncoderHost`.

**مؤثر AE:** DLL يصدّر `EffectMainExtra2` + `PluginDataEntryFunction2`، ويستخدم
`PF_InData/PF_OutData/PF_ParamDef`، مع `xGPUFilterEntry` لمسار GPU.

كل هذه العقود قابلة للتحقق مباشرة من أسماء التصدير ومن `PresetEffects.xml`
ومن بنية `.epr` — دون الحاجة إلى تفكيك.
