# 04 — واجهات الأتمتة والسكربتات

## 1. أربع بوابات للأتمتة

| البوابة | المكوّنات | الجمهور |
|---|---|---|
| ExtendScript (DOM كلاسيكي) | `extendscript.dll`, `dvascripting.dll`, `dvascriptingES.dll`, `ScriptLayerPPro.dll` | سكربتات `.jsx` وأدوات الاستوديو |
| QE DOM (واجهة داخلية غير موثّقة) | `ScriptLayerPProQE.dll` | أتمتة متقدمة/هشّة |
| UXP (JavaScript حديث) | `dvauxphost.dll`, `dvauxpui.dll`, `UXP/plugins/*` | لوحات حديثة، Node-like |
| CEP/CSXS (HTML/CEF) | `csxsmanager.dll`, `PlugPlug.dll`, `CEPHtmlEngine` | إضافات ويب قديمة (Frame.io...) |

## 2. مسار ExtendScript

```
.jsx  →  extendscript.dll (محرك ES3)
      →  dvascriptingES.dll (ربط المحرك بنموذج كائنات DVA)
      →  ScriptLayerPPro.dll (كائنات Premiere: app, project, sequence, clip...)
      →  dvascripting.dll (جسر C++ عام + تسجيل الكائنات)
      →  Backend/Mezzanine (التنفيذ الفعلي)
```

الأدلة:

- `SL.ExecuteJSFile - 1 argument: path to a *.jsx file.` — سلسلة داخل
  `ScriptLayerPPro.dll` تكشف واجهة تنفيذ ملفات `.jsx` برمجياً.
- المفتاح `--executescript` موجود في سلاسل نفس الوحدة (ومع `PProHeadless.exe`
  يسمح بتشغيل سكربت بلا واجهة).
- `AMT/application.xml` يعلن `SupportsESTK=true` و`OMVDictionary=dynamic`، أي أن
  البرنامج يصدّر قاموس كائنات ديناميكياً لـ ESTK (ExtendScript Toolkit).
- `Settings/premierepro-25.jsx` هو جسر BridgeTalk الرسمي: يفتح الملفات، ينفّذ
  نصاً، ويغلق التطبيق.

## 3. نموذج كائنات ExtendScript (868 رمزاً مستخرجاً)

القائمة الكاملة في `artifacts/extendscript_dom_symbols.txt`. التصنيف الوظيفي:

**التطبيق والجلسة**
`appVersion`, `appLocale`, `appName`, `appStatus`, `appInfo`, `appInstance`,
`getAppPath`, `quit`, `bringToFront`, `isDocumentOpen`.

**المشروع**
`newProject`, `openDocument`, `save`, `saveAs`, `closeDocument`, `createBin`,
`createSmartBin`, `deleteBin`, `consolidateDuplicates`, `importFiles`,
`addProject`, `archiveProduction`, `applyProjectSnapshot`,
`addPropertyToProjectMetadataSchema`, `attachCustomProperty`.

**التسلسل**
`createNewSequence`, `createNewSequenceFromClips`, `createSubsequence`,
`deleteSequence`, `activeSequence`, `getActiveSequence`, `autoReframeSequence`,
`automateToSequence`, `addTracks`, `exportTimeline`.

**المقاطع والمسارات**
`addVideoEffect`, `addAudioEffect`, `addTransition`, `addKey`, `addInput`,
`areKeyframesSupported`, `attachProxy`, `detachProxy`, `changeMediaPath`,
`canChangeMediaPath`, `createSubClip`, `convertImageSequencesToClips`,
`convertSyntheticsToClips`, `getAudioTrackAt`, `audioTracks`, `videoTracks`.

**العلامات والترجمة**
`createMarker`, `deleteMarker`, `createCaptionTrack`, `containsSpeechTrack`.

**التصدير** (أغنى عائلة)
`exportAsMediaDirect`, `exportWithPresetObject`, `exportAsProject`,
`exportAAF`, `exportOMF`, `exportFinalCutProXML`, `exportAsFinalCutProXML`,
`exportToAME`, `exportFrameBMP/DPX/GIF/JPEG/PNG/TIFF/Targa`, `encodeFile`,
`encodeProjectItem`, `encodeSequence`, `getExporters`, `getExportFileExtension`,
`applyLumetriPreset`, `exportDirect`.

**Batching/AME**
`addDLToBatch`, `addXMLToBatch`, `addTeamProjectsItemToBatch`,
`addNewMediaMapping` (من `dvascriptedworkflow.dll`).

> ملاحظة: الأسماء أعلاه مأخوذة من سلاسل الثنائيات، وليست توثيقاً رسمياً؛ بعضها
> معاملات/خصائص وليست دوالاً. لكنها تعطي خريطة كاملة تقريباً لواجهة DOM.

## 4. QE DOM

`ScriptLayerPProQE.dll` (3.97 MB، ~492 رمزاً) هو طبقة «Quick Edit» الداخلية التي
تستخدمها أدوات Adobe نفسها. تُميَّز عن DOM العادي بـ:

- كائن `qe` عالمي يحوي `qe.project` و`qe.sequence`، ودوال مثل
  `qe.project.getActiveSequence()`.
- وصول مباشر لعمليات الجدول الزمني (إدراج/تحريك/تثبيت) بلا تحقق كامل من
  الصلاحية — لهذا تُعدّ هشّة بين الإصدارات.
- تعتمد على `dvascripting` نفسها، لذلك تعمل من أي سياق ExtendScript.

## 5. UXP

9 إضافات في `UXP/plugins/`:

| المعرّف | الوظيفة |
|---|---|
| `com.adobe.ccx.start` | الشاشة الرئيسية |
| `com.adobe.dva.creative-copilot` | مساعد الذكاء الاصطناعي |
| `com.adobe.dva.export.queue` | طابور التصدير |
| `com.adobe.dva.export.settings` | إعدادات التصدير |
| `com.adobe.dva.importer` | واجهة الاستيراد |
| `com.adobe.dva.preset.manager` | إدارة القوالب |
| `com.adobe.dva.progress` | شريط التقدّم |
| `com.adobe.dva.quick.export` | التصدير السريع |
| `com.adobe.dva.text` | النصوص/العناوين |

اكتشاف مهم: كل `manifest.json` يعلن `host.dependencies` بأسماء وحدات أصلية —
أي أن UXP لا يعتمد على ExtendScript، بل على **جسور C++ مباشرة**. الوحدات
المعلنة (20):

`dvascripting` (7)، `dvauxpui` (7)، `sDMEvent` (6)، `ExportSettings` (4)،
`MediaCore.Backend` (4)، `dvamediatypes` (3)، `MZ.Scripting` (3)،
`BatchEncoder` (2)، `UIF` (2)، `dvaappsupport` (2)، `dvaworkspace`، `Batch`،
`cescripting`، `MediaCore.SpeechToText`، `MediaCore.EAClient`، `MediaBrowser`،
`HSL.Scripting`، `RegisteredDirectories`، `EncoderHost`، `dvatranscription`.

هذه الأسماء هي **واجهة API الحقيقية** لإضافات UXP في Premiere، وليست أسماء
مجلدات عرضية.

## 6. CEP / CSXS

- 5 إضافات: `com.adobe.frameio`، `com.adobe.DesignLibraries.angular.2015.1`،
  `com.adobe.LABOR.LearningPanel`، `com.adobe.susi-dva.extension`،
  `com.adobe.URLAnchorExtract.extension`.
- السجل: `Software\Adobe\CSXS.12` (CSXS الإصدار 12) — يحدّد مسار `.debug` ومنافذ
  التصحيح.
- المضيف: CEF **99.2.15** (Chromium 99) — قديم، ويشغّل HTML/JS محلياً.
- `PlugPlug.dll` (4.8 MB) هو جسر CEP↔التطبيق (يصدّر آلاف الرموز).

## 7. BridgeTalk

| البند | القيمة |
|---|---|
| المعرّف | `premierepro-25.0` |
| رمز الاتصال | `/adobe/bridgetalk/premierepro-25.0` |
| مجموعة | `/adobe/bridgetalk/groups/cs/4/premierepro-9.0` وما يعادلها |
| الاستخدام | `app.openDocument`, `document.importFiles`, `app.quit` من تطبيقات Adobe أخرى |

## 8. مفاتيح سطر الأوامر المرشّحة

استُخرجت من سلاسل `ScriptLayerPPro.dll` و`dvascriptingES.dll` و`PProHeadless.exe`:

| المفتاح | الدلالة |
|---|---|
| `--executescript <file.jsx>` | تنفيذ سكربت عند الإقلاع (يعمل مع Headless) |
| `-nostartupscreen` | تعطيل شاشة الترحيب |
| `-specifier` | تمرير معرّف BridgeTalk |
| `-instance` / `-master` | تعدد النسخ/وضع رئيسي |
| `-installer` | سياق تثبيت |
| `-cache` | مسار/تحكم بالكاش |
| `-noparam` | بلا معاملات |
| `-dumpparams` | تفريغ المعاملات (تشخيص) |
| `-loadpreset` / `-savepreset` | تحميل/حفظ إعداد |
| `-loadleg` | تحميل «legacy»؟ (سياق غير مؤكد) |
| `--enable-nodejs`, `--expose-gc`, `--mixed-context` | خيارات Node.js لمضيف N-API |

> تنبيه: بعض هذه السلاسل قد تنتمي لمكوّنات مضمنة (CEF/Node) وليست مفاتيح
> Premiere نفسها؛ التحقق النهائي يتطلب تجربة تشغيل، وهو خارج نطاق التحليل
> الساكن.

## 9. مسار C++ SDK

إلى جانب السكربتات، يوجد SDK إضافات C++ (نفس ABI في
[03-plugins.md](03-plugins.md)): `xImportEntry` للمستوردين و`xSDKExport`
للمصدّرين. أي أداة خارجية تحتاج أداءً عالياً (ترميز/فك ترميز مخصص) تكتبها
كإضافة `.prm`، لا كسكربت.
