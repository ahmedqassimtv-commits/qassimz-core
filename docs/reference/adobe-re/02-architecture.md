# 02 — البنية المعمارية

![architecture](diagrams/architecture.svg)

> الرسم مولَّد من `tools/diagrams.py` اعتماداً على جداول استيراد PE وقائمة
> التصدير وأدلة المجلدات.

## 1. الطبقات كما تكشفها الاعتماديات

من تحليل 7,463 حافة استيراد داخلية، بُدئ من `Adobe Premiere Pro.exe` ووُصل إلى
**236 وحدة** فقط (853 وحدة غير قابلة للوصول ساكنياً لأنها تُحمَّل بـ
`LoadLibrary`). أعماق الطبقات:

| العمق | العدد | أمثلة |
|---:|---:|---|
| 0 | 1 | `Adobe Premiere Pro.exe` |
| 1 | 6 | `dvacore`, `Frontend`, `prm`, CRT |
| 2 | 64 | `Backend`, `Mezzanine`, `dvaui`, `dvaappsupport`, `ImporterHost`, `ExporterHost`, `dvascripting`, `dvauxphost`, `GPUFoundation`, `HSL`... |
| 3 | 104 | `dvascriptingES`, `ExporterHost`, `dvaaudiotoolkit`, `AdobeXMP`, `CodecSupport`, `DynamicLink`... |
| 4 | 42 | `ACE`, `AGM`, `onnxruntime`, `DirectML`, `DNxHR`, `ProResOpt`, `MC encoders`... |
| 5 | 17 | `IPP`, `MKL`, `MC decoders`, `CEG Scaling`... |
| 6 | 2 | `libiomp5md`, `MOG_Framework` |

## 2. الوحدات المركزية (عدد الثنائيات التي تستوردها)

| الوحدة | المستخدمون | الوظيفة المستنتجة |
|---|---:|---|
| `dvacore.dll` | 576 | نواة الإطار: تسجيل الوحدات، المهام، سلاسل، Plugin Registry |
| `dvamediatypes.dll` | 199 | أنواع الوسائط (معدل إطارات، timecode، قنوات) |
| `VideoFrame.dll` | 191 | تمثيل الإطار وتسليمه بين الطبقات |
| `dvaui.dll` | 191 | أدوات الواجهة الأساسية |
| `GPUFoundation.dll` | 162 | تجريد GPU (CUDA/D3D/OpenCL/Vulkan) |
| `ASLFoundation.dll` | 154 | طبقة منصة Adobe (ملفات، عمليات، خيوط) |
| `U.dll` | 145 | أدوات Unicode/سلاسل |
| `dvaappsupport.dll` | 144 | دعم التطبيق (تفضيلات، مسارات، تشغيل) |
| `ImageRenderer.dll` | 98 | راسم صور |
| `Backend.dll` | 93 | محرك المشروع/المونتاج |
| `prm.dll` | 86 | تحميل وربط وحدات الإضافات (`.prm`) |
| `dvaworkspace.dll` | 77 | إدارة اللوحات ومساحات العمل |
| `PF.dll` | 71 | طبقة After Effects للفلاتر (PF = Plug-in Framework) |
| `ColorSpaceConverter.dll` | 63 | تحويل فضاءات الألوان |
| `dvascripting.dll` | 54 | نواة الجسر السكربتي (محرك كائنات) |
| `VideoRenderer.dll` | 42 | عرض الفيديو |
| `UIFramework.dll` | 40 | إطار اللوحات/العناصر |
| `dvanet.dll` | 40 | شبكة/سحابة |

> `vcruntime140/msvcp140` تظهر بأرقام أعلى (818–962) لأنها CRT مشتركة، وليست
> جزءاً من منطق البرنامج.

## 3. عملاقا المنطق: Backend وMezzanine

| الوحدة | الحجم | التصديرات | أبرز ما تستورده |
|---|---:|---:|---|
| `Backend.dll` | 33.3 MB | **3,515** | `dvacore` (558)، `dvascripting` (298)، `dvacaptioning` (193)، `MediaFoundation` (124)، `AdobeXMP` (123) |
| `Mezzanine.dll` | 29.0 MB | **3,700** | `Backend` (800)، `dvacore` (530)، `dvaui` (348)، `dvascripting` (312)، `UIFramework` (285)، `VideoRenderer` (128) |
| `dvaui.dll` | 34.3 MB | **21,158** | `dvacore` (412)، `USER32` (160)، `dvascripting` (151) |

الاستنتاج: **لا توجد حدود صلبة بين الواجهة والمنطق**؛ `dvaui` يصدّر 21,158 رمزاً
الرموز ويستورد `dvascripting` مباشرة، ما يعني أن نموذج الكائنات السكربتي
(ExtendScript) مرتبط بالواجهة نفسها، وليس بطبقة خدمة منفصلة.

## 4. تسلسل الإقلاع المستنتج

```
Adobe Premiere Pro.exe
   └─ LoadLibrary(dvacore.dll)          ← 20 دالة فقط من dvacore
        ├─ dvaappsupport.dll            ← التفضيلات، المسارات، بيئة التشغيل
        ├─ prm.dll                      ← سجل أنواع الإضافات
        ├─ Scanning: PlugIns/**/*.{prm,aex}
        ├─ Frontend.dll                 ← بناء الواجهة (يستورد dvaui, hsl, UIFramework)
        │     └─ dvaworkspace.dll       ← استعادة مساحة العمل من xml/*LAYOUT.xml
        ├─ Backend.dll                  ← فتح/إنشاء المشروع
        ├─ Mezzanine.dll                ← خط الوسائط والجدول الزمني
        ├─ dvascripting + ScriptLayerPPro (+QE)
        ├─ dvauxphost.dll               ← تشغيل إضافات UXP
        └─ csxsmanager.dll              ← تشغيل لوحات CEP
```

الأدلة: `Adobe Premiere Pro.exe` يستورد من `dvacore` 20 دالة ومن `KERNEL32`
24 دالة فقط؛ كل شيء آخر يمر عبر سجل `dvacore`. كما أن `dvaapprelauncher.exe`
وُجد لإعادة التشغيل بعد التحديث (يدعم فرضية وجود مسار «تحديث ثم إقلاع»).

## 5. بنية تحتية مشتركة

| الطبقة | المكوّنات |
|---|---|
| خيوط/توازٍ | `tbb.dll`, `tbb12.dll`, `concrt140.dll`, `libiomp5md`, `boost_thread` |
| نصوص/ترميز | `ICU 71` (icuuc/icuin/icudt)، `U.dll`, `typesupport`, `zstring` |
| XML/وسائط وصفية | `xerces`, `libxml2`, `AdobeXMP`, `dvametadataDB` |
| شبكة | `dvanet`, `dvanetsync`, `libeay32`, `libssl-3-x64`, `WinHTTP` |
| ضغط/أرشيف | `libzip`, `zlib` (داخل `libzip`)، gzip لملفات `.prproj` |
| JSON/JS | `scintilla` (محرر نصوص)، `libdynamic-napi`, `extendscript` |

## 6. لماذا 853 وحدة «غير مرئية»؟

- الإضافات (`.prm`/`.aex`) تُحمَّل بمسار الاكتشاف في `PlugIns/` ثم `LoadLibrary`.
- المُرمِّزات (`mc_*`) تُحمَّل عند أول استخدام لصيغة.
- وحدات GPU/ML تُحمَّل حسب عتاد الجهاز (`GPUSniffer.exe` يقرر).
- لوحات CEP/UXP تعمل في عمليات/سياقات منفصلة.

هذا يفسّر أيضاً لماذا لا يكفي التحليل الساكن وحده لرسم «كل» الاعتماديات: أي
تحليل ديناميكي (ETW/Procmon) سيكشف أضعاف هذا العدد عند التشغيل الفعلي.

## 7. ملاحظات معمارية دقيقة

1. **Dynamic Link** يُنفَّذ كعملية منفصلة (`dynamiclinkmanager.exe` +
   `PProDynamicLinkServer.dll` + `EAPrBridge/EAMedia/EAProjectBridge`) — أي أن
   الجسر مع After Effects/Audition قائم على IPC وليس استدعاءً داخلياً.
2. **Frame.io** مدمج كطبقتين: `frameiosdk/frameioclient/frameioauth` (أصلية)
   و`CEP/extensions/com.adobe.frameio` (واجهة).
3. **Team Projects** له خادم محلي مستقل (`TeamProjectsLocalHub.exe`) — نموذج
   «خادم محلي + عميل» وليس مشاركة ملفات مباشرة.
4. **C2PA** (`adobe_c2pa.dll`, `contentauthenticity.dll`) يوضح دعم Content
   Credentials على مستوى الكتابة/القراءة.
