# 09 — خريطة التصدير وواجهات C++ الداخلية

## 1. الحجم الكلي

بعد رفع حدّ قارئ PE (انظر §6)، أُحصي **414,504 رمزاً مُصدَّراً** موزعة على
**1,088** ثنائياً. هذا ليس «واجهة عامة» بل سطح C++ كامل مُصدَّر — ظاهرة نموذجية
لبناء Windows بـ`__declspec(dllexport)` على مستوى الصنف.

| الثنائي | التصديرات | أبرز مساحات الأسماء |
|---|---:|---|
| `mocha` plugins (Qt/OpenCV مضمّنة) | 25,048 / 9,055 / 8,293 | `Layercam`, `LC`, `cv` |
| `dvaui.dll` | 21,158 | `dvaui`, `controls`, `skins`, `ui`, `layout` |
| `libcef.dll` | 13,408 | `v8`, `internal`, `compiler` |
| `svml_dispmd.dll` | 13,053 | (رموز بيانات) |
| `BEE.dll` | 12,624 | `BEE_VectorStream`, `VTDB_*`, `bee` |
| `mkl_core.dll` | 12,558 | (بيانات Intel MKL) |
| `MSDK_Pro_1.1.12.dll` | 9,653 | `Pro`, `MSDK`, `Metadata`, `Packaging` |
| `opencv_world452.dll` | 7,974 | `cv`, `detail`, `dnn`, `gapi` |
| `xerces.dll` | 7,625 | `xercesc_3_2` |
| `Backend.dll` | 3,515 | `BE`, `Scripting`, `TextDocument` |
| `Mezzanine.dll` | 3,700 | `MZ`, `SequenceActions`, `ProjectActions` |
| `dvacore.dll` | 3,492 | `dvacore`, `utility`, `filesupport`, `threads` |
| `dvaworkspace.dll` | 2,790 | `workspace`, `sharedui`, `coachmark` |
| `dvascripting.dll` | 1,574 | `dvascripting`, `dom`, `definition` |
| `dvaappsupport.dll` | 934 | `dvaappsupport`, `utility`, `analytics`, `twisted` |
| `ImporterHost.dll` | 650 | `ML::FileImporter`, `Importer`, `ImporterModule` |
| `ExporterHost.dll` | 45 | `ML::AudioChannelConfigurationParam`, `MatchSource` |

## 2. أنواع الرموز (دلالة على نمط التصميم)

| الوحدة | دوال | منشئات | مدمرات | vftable | vbtable | قوالب |
|---|---:|---:|---:|---:|---:|---:|
| `dvaui` | 13,230 | 1,769 | 651 | **3,725** | 799 | 8 |
| `dvacore` | 2,526 | 474 | 178 | 101 | 24 | 15 |
| `Backend` | 2,810 | 190 | 77 | 157 | 38 | 34 |
| `Mezzanine` | 3,432 | 131 | 84 | 14 | 2 | 0 |
| `dvascripting` | 524 | 429 | 154 | 173 | 16 | 25 |
| `ImporterHost` | 567 | 11 | 9 | 35 | 22 | 0 |

**قراءة:** تصدير 3,725 `vftable` من `dvaui` يعني أن **كل أصناف الواجهة تقريباً
مُصدَّرة** (لا تُخفى)، وهذا يسهّل الهندسة العكسية لكنه يجعل ABI هشّاً: أي تغيير
في ترتيب الدوال الافتراضية يكسر التوافق بين الإصدارات.

## 3. خريطة مساحات الأسماء الدالة على البنية الداخلية

### `Backend.dll` → `BE`
| المساحة الفرعية | العدد | الدلالة |
|---|---:|---|
| `BE` (جذر) | 3,497 | المشروع/المونتاج |
| `Scripting` | 298 | الجسر إلى DOM (تفسّر لماذا Backend يستورد `dvascripting`) |
| `TextDocument` | 153 | محرّر النصوص/العناوين |
| `MarkerUtils` | 149 | العلامات |
| `Text` | 95 | نموذج النص |
| `MRUTextStyle` | 87 | أنماط النص (Most Recently Used) |
| `SequenceUtils` | 83 | أدوات التسلسل |

### `Mezzanine.dll` → `MZ`
`SequenceActions` (271)، `ProjectActions` (111)، `ProjectItemHelpers` (107)،
`Graphics` (81)، `ClipActions` (76)، `Utilities` (74)، `SequenceUtils` (70).

**استنتاج:** Mezzanine يطبّق **نمط Command/Action** (كل عملية تحرير صنف
`*Actions`) — ما يفسّر دعم Undo/Redo المتقدّم (`dvaundo.dll`).

### `dvaui.dll`
`dvaui` (21,629)، `controls` (11,359)، `skins` (3,394)، `ui` (2,998)،
`layout`، وإصدارات `v5/v6/v7` — أي نظام «جلود» (skins) متعدد الإصدارات لتوافق
الواجهات القديمة.

### `dvacore.dll`
`utility` (660)، `std` (561)، `filesupport` (521)، `debug` (304)،
`config` (271)، `threads` (201).

هذه هي «المكتبة القياسية» الخاصة بـAdobe: ملفات، تهيئة، خيوط، تشخيص.

### `dvaappsupport.dll`
`analytics` (178!) — تتبّع/قياس، `twisted` (164) — طبقة ملتوية للتوافق/الالتفاف،
`stock` (128)، `cloudservice` (80)، `http` (54).

وجود `analytics` بهذا الحجم يعني أن جمع الاستخدام/التليمتري مدمج في طبقة الدعم،
لا في إضافة منفصلة.

### `dvaworkspace.dll`
`workspace` (1,426)، `sharedui` (1,015)، `skins` (176)، `coachmark` (134)،
`WorkspaceFrame` (121)، `TopLevelWindow` (104) — نظام النوافذ واللوحات
و«Coach Marks» (تلميحات الاستخدام).

### `ImporterHost.dll` → `ML`
`FileImporter` (159)، `Importer` (83)، `ImporterModule` (82)،
`ImporterFactory` (53)، `ConformedAudioSourceFile` (29)، `AudioSourcePool` (19).
و`ML` هنا = **Media Layer** (طبقة الوسائط) وليست Machine Learning.

### `dvascripting.dll`
`dom` (142)، `definition` (95)، `allocator` (198) — أي أن نموذج DOM يُعرَّف
ببيانات (`definition`) ويُنفَّذ عبر `dom`.

## 4. ما الذي يعنيه هذا عملياً

1. **لا توجد واجهة C مستقرة** داخلية: كل شيء C++ mangled. أي ربط خارجي
   (Python/Node) يحتاج إما واجهة سكربتية (ExtendScript/UXP) أو إضافة `.prm`.
2. **التصدير الكامل = خريطة مجانية**: يمكن استخراج أسماء الأصناف والمساحات دون
   تفكيك، وهي طريقة فعّالة لتوثيق البنية (ما فعلناه هنا).
3. **هشاشة ABI**: تصدير vtables يعقّد التحديثات؛ لهذا تعتمد Adobe على ABI
   إضافات ثابت (`xImportEntry`...) وليس على تصدير C++ للخارج.

## 5. أسماء مختارة ذات دلالة

- `BEE_VectorStream` (795) — تدفّق متجهات في `BEE.dll` (محرّر الموجات/الصوت؟).
- `VTDB_DefaultZeroMFloat` (174) — قاعدة أنواع/قيم افتراضية.
- `SemanticAutoTone` (8) في `VideoFilterHost` — ربط مباشر بنموذج AutoTone.
- `MatchSource`, `SpeechUtils` في `ExporterHost` — منطق «مطابقة المصدر» وتحليل
  الكلام أثناء التصدير.
- `coachmark`, `TopLevelWindow` في `dvaworkspace` — نظام التلميحات والنوافذ.

## 6. ملاحظة منهجية مهمة (فخّ في الأدوات)

`pefile` يحدّ افتراضياً عدد رموز التصدير بـ**8,192**. النتيجة الأولى كانت
تُظهر `dvaui = 8,192` وهو رقم «مستدير» مريب؛ عند التحقق من رأس PE:
`NumberOfFunctions = 21,158`. الحل: تمرير
`pefile.PE(path, fast_load=True, max_symbol_exports=200000)`.

هذا يوضّح قاعدة عامة في الهندسة العكسية: **أي رقم مستدير (2^n) يجب التحقق منه
من المصدر الأصلي**، وإلا بُني التحليل على بيانات مقتطعة.
