# 10 — UXP وCEP: طبقات الواجهة الحديثة

## 1. إضافات UXP (9)

| المعرّف | الملفات | الحجم | أدنى إصدار مضيف | ملاحظة |
|---|---:|---:|---|---|
| `com.adobe.ccx.start` | 475 | 39.4 MB | 22.5.0 | الشاشة الرئيسية، تدعم PS/AI/AN/PR/AE/ID/XD |
| `com.adobe.dva.creative-copilot` | 11 | 0.9 MB | 23.5.0 | مساعد AI |
| `com.adobe.dva.export.queue` | 9 | 0.8 MB | 14.3 | طابور التصدير |
| `com.adobe.dva.export.settings` | 35 | 1.4 MB | 22.3 | إعدادات التصدير |
| `com.adobe.dva.importer` | 14 | 1.1 MB | — | الاستيراد |
| `com.adobe.dva.preset.manager` | 7 | 1.3 MB | — | إدارة القوالب |
| `com.adobe.dva.progress` | 8 | 0.9 MB | — | التقدّم |
| `com.adobe.dva.quick.export` | 10 | 1.0 MB | — | تصدير سريع |
| `com.adobe.dva.text` | 30 | 1.9 MB | — | النصوص |

**بنية الحزمة:** `manifest.json` + `index.html` + `static/js/main.js` (حزمة
webpack مصغّرة) + `static/css` + `asset-manifest.json`. لا مصادر TS/JS أصلية
(كلها مبنية مسبقاً)، ما يجعل التعديل عملياً صعباً لكن القراءة ممكنة.

## 2. إطار «Torq» الداخلي

`com.adobe.ccx.start` يحوي **2,041** إشارة إلى `Torq`/`pushTemplateNode` —
أي أن Adobe تستخدم إطار واجهة داخلياً اسمه **Torq** (قالب/View Model مع
`register`, `makeNode`, `makeComponent`, `runBinder`, `$_scope`) بدلاً من
React. كما تستخدم فئات Spectrum CSS (`spectrum-Button`, `spectrum-Button--primary`).

هذا يفسّر لماذا تبدو لوحات UXP «أصلية» رغم أنها HTML: Torq يبني DOM افتراضياً
من قوالب مشابهة لـJSX، ويدير إعادة الاستخدام/التحريك.

## 3. كيف تصل UXP إلى الوحدات الأصلية

ليست عبر ExtendScript، بل عبر **وحدات أصلية تُحقن في سجل webpack** بأسمائها:

| الوحدة | مرات الظهور في الحزم | الاستخدام |
|---|---:|---|
| `dvascripting` | 2–6 لكل إضافة | تنفيذ أوامر/كائنات DVA |
| `dvauxpui` | 2–7 | عناصر واجهة أصلية (Spectrum) |
| `ExportSettings` | حتى 114 في `export.settings` | نموذج إعدادات التصدير |
| `sDMEvent` | 2 | أحداث «sDM» (Source/Data Manager) |
| `dva.` | حتى 22 في `text` | كائنات DVA عامة |
| `batch`, `MediaCore.Backend`, `MZ.Scripting`, `HSL.Scripting`, `MediaBrowser`, `EncoderHost`, `dvatranscription`, `MediaCore.SpeechToText`, `MediaCore.EAClient`, `UIF`, `RegisteredDirectories`, `cescripting` | حسب الـmanifest | جسور مباشرة لوحدات C++ |

**الاستدلال:** أسماء هذه الوحدات تُطابق أسماء DLL/مساحات أسماء في البرنامج
(`MediaCore.Backend` → `Backend.dll`، `MZ.Scripting` → `Mezzanine`،
`HSL.Scripting` → `HSL.dll`)، أي أن UXP هو **واجهة رقيقة فوق نفس واجهات C++**
وليس طبقة مستقلة.

## 4. Node.js داخل UXP

بعض الحزم تستدعي `require("fs")`, `require("os")`, `require("util")`,
`require("perf_hooks")`, وحتى `node-fetch`. أي أن UXP في Premiere يشغّل سياق
Node مضمّناً — قوة كبيرة للتوسيع، وسطح هجوم كبير عند تثبيت إضافة خارجية.

## 5. CEP/CSXS (5 إضافات)

| الإضافة | الحجم | ملاحظة |
|---|---:|---|
| `com.adobe.DesignLibraries.angular.2015.1` | 108.9 MB | مكتبات التصميم (Angular) |
| `com.adobe.frameio` | 55.4 MB | مراجعة/مشاركة Frame.io |
| `com.adobe.LABOR.LearningPanel` | 11.0 MB | لوحة التعلّم |
| `com.adobe.susi-dva.extension` | 0.5 MB | جسر SUSI |
| `com.adobe.URLAnchorExtract.extension` | 0.5 MB | استخراج مرساة URL |

كلها تعمل داخل **CEF 99** (Chromium 99، 2022) مع أعلام خطيرة:

```
--enable-nodejs --mixed-context --allow-file-access-from-files
--high-dpi-support=1 --disable-accelerated-video-decode
```

- `--allow-file-access-from-files` + Node = إضافة CEP تستطيع قراءة/كتابة أي ملف
  يصل إليه المستخدم.
- `--mixed-context` = دمج سياقي JS، ما يزيد احتمال تسريب الكائنات.
- CSXS.12 في السجل (`Software\Adobe\CSXS.12`) يحدد منافذ التصحيح و`.debug`.

## 6. مقارنة سريعة

| البُعد | ExtendScript | UXP | CEP |
|---|---|---|---|
| اللغة | ES3 | JS حديث + Node | HTML/JS + Node |
| العزل | داخل العملية | داخل العملية (سياق V8) | عملية CEF منفصلة |
| الوصول للـAPI | DOM كامل (868 رمزاً) | وحدات أصلية محددة | CSXS + ExtendScript جسر |
| الأداء | ضعيف | جيد | متوسط |
| الأمان | متوسط | منخفض (Node) | منخفض (Node + file access) |
| الحالة | موروث لكن مدعوم | الجيل الحالي | موروث |

## 7. توصيات للتوسيع

- لوحتك الجديدة: **UXP** لأنها المسار الرسمي، مع `dvauxpui` لعناصر متوافقة.
- أتمتة سريعة/داخلية: ExtendScript أو QE (أسرع تطويراً، لكن هشّ بين الإصدارات).
- لا تعتمد على CEP لمشروع جديد: CEF 99 قديم وأعلامه الأمنية واسعة.
