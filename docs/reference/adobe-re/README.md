# هندسة عكسية — Adobe Premiere Pro 2025 (25.1.0.73)

**حزمة تحليل ساكن (Static Reverse Engineering) كاملة لبنية البرنامج المثبّت في
`F:\adobe\Adobe\Adobe Premiere Pro 2025`.**

للتصفح السريع: افتح [index.html](index.html).

| البند | القيمة |
|---|---|
| الإصدار | 25.1.0.73 (ProductVersion 25.1) |
| عدد الملفات | 15,850 |
| الحجم | ‎4.39 GB‎ |
| ملفات PE المفحوصة | 1,101 (exe/dll/aex/prm/8BX/8BF/8BI/vst3) |
| تاريخ البناء السائد | 2024-11-19 (723 ملفاً) |
| سلسلة الأدوات | MSVC 14.38 (VS 2022 17.8) للأغلبية، مع 14.36/14.40/10.0 لمكوّنات أقدم |
| المنصة | Windows x64، GUI (1,034) + CUI (67) |

---

## نطاق العمل ومنهجيته

التحليل **ساكن بالكامل**: لم يُشغَّل البرنامج، ولم تُحقن أي عملية، ولم تُفكّك
(decompile) أي دالة. كل الاستنتاجات مستخرجة من:

1. جداول الاستيراد/التصدير في رؤوس PE لكل ثنائي.
2. موارد PE (نسخ، manifests، PiPL عند وجوده).
3. توقيعات الملفات (Authenticode) وبصمات SHA-256.
4. ملفات البيانات والتهيئة (‎.prproj / .epr / .sqpreset / .mogrt / .xml / .json‎).
5. استخراج السلاسل النصية (ASCII + UTF-16LE) من الثنائيات الأساسية.
6. بنية المجلدات والأصول المرفقة (تظليل GPU، نماذج تعلّم آلي، قواميس).

الأدوات والسكربتات القابلة لإعادة التشغيل موجودة في `tools/`، والنتائج الخام في
`data/`، والمخرجات المنقّاة في `artifacts/`.

---

## خريطة المستندات

| الملف | المحتوى |
|---|---|
| [01-install-map.md](01-install-map.md) | خريطة التثبيت، وظيفة كل مجلد، إحصاءات الامتدادات، بيانات الحزمة |
| [02-architecture.md](02-architecture.md) | الطبقات المعمارية، رسم بياني، جدول الاعتماديات، تسلسل الإقلاع |
| [03-plugins.md](03-plugins.md) | نظام الإضافات: ‎.aex / .prm‎، نقاط الدخول، واجهة المضيف/الإضافة |
| [04-scripting.md](04-scripting.md) | ExtendScript وQE DOM وUXP وCEP وBridgeTalk ومفاتيح سطر الأوامر |
| [05-formats.md](05-formats.md) | صيغ الملفات: prproj، epr، sqpreset، mogrt، spi1d، PTX/CSO/CLZ، Eve |
| [06-media-ml.md](06-media-ml.md) | خط الترميز، مسار GPU/Mercury، نماذج التعلّم الآلي والنسخ التلقائي |
| [07-integrity.md](07-integrity.md) | التوقيعات الرقمية، ملفات معدّلة، ملاحظات أمنية، حدود التحليل |
| [08-methodology.md](08-methodology.md) | منهجية العمل، السكربتات، القيود، وكيف تعيد النتائج |
| [09-api-map.md](09-api-map.md) | خريطة 414,504 رمزاً مُصدَّراً ومساحات الأسماء الداخلية |
| [10-uxp-cep.md](10-uxp-cep.md) | UXP وCEP وإطار Torq ووحدات الجسور الأصلية |
| [11-prproj-schema.md](11-prproj-schema.md) | مرجع كامل لمخطط .prproj (633 وسماً) |

الرسوم: `diagrams/architecture.svg`، `diagrams/plugin_abi.svg`، `diagrams/fanin.svg`.

---

## أهم النتائج في صفحة واحدة

**1) نواة صغيرة وواجهة عملاقة.**
`Adobe Premiere Pro.exe` (7.6 MB) يستورد **14 مكتبة فقط**، أهمها `dvacore.dll`.
`dvacore` هو مركز النظام: **576 ثنائياً** يستورده مباشرة؛ يليه
`dvamediatypes` (199)، `VideoFrame` (191)، `dvaui` (191)، `GPUFoundation` (162)،
`dvaappsupport` (144)، ثم `Backend` (93).

**2) الطبقات:**
`exe → dvacore/dvaappsupport → Frontend + Backend + Mezzanine + dvaui + dvascripting
→ ImporterHost/ExporterHost/VideoFilterHost/AudioFilterHost → codecs + GPU + ML`.

**3) محرّكا البيانات:**
`Backend.dll` يصدّر **3,515** رمزاً و`Mezzanine.dll` **3,700**، و`dvaui.dll`
**21,158** — أي أن الواجهة والمنطق مكتوبان بـ C++ بكثافة تصدير عالية (بدون PDB).

**4) الإضافات تُحمَّل ديناميكياً:**
236 وحدة فقط قابلة للوصول عبر الاستيراد الساكن؛ **853** وحدة (كل الإضافات
والمُرمِّزات والمساعدات) تُحمَّل بـ `LoadLibrary` عند الطلب.

**5) عائلات نقاط دخول الإضافات (مستخرجة من جداول التصدير):**

| نقطة الدخول | العدد | النوع |
|---|---|---|
| `xImportEntry` | 39 | مستورد وسائط |
| `xSDKExport` | 23 | مُصدِّر وسائط |
| `xTransmitEntry` | 6 | بث/إخراج شاشة |
| `xProjectConverterEntry` (+`WithAAFSupport`) | 5+1 | محوّل مشاريع (AAF/FCPXML/OTIO/IMF) |
| `xPlayEntry` / `xRendererEntry` | 1 / 1 | لاعب/راسم MediaCore |
| `EffectMain` / `EffectMainExtra` / `EffectMainExtra2` | 149/151/15 | مؤثرات After Effects |
| `FilterMain` | 120 | فلاتر فيديو أصلية |
| `PluginDataEntryFunction` / `...2` | 393/76 | بيانات وصفية + ABI الحديث |
| `xGPUFilterEntry` | 52 | مسار Mercury GPU |

**6) صيغة المشروع كائنّية مسطّحة:** `.prproj` = gzip + XML جذره `PremiereData`،
يحتوي جدول كائنات مسطّحاً (‎ObjectID/ObjectRef/ClassID/ObjectURef‎) بـ **534** وسماً في مشروع واحد و**633** وسماً عبر 30 مشروعاً، وليس شجرة متداخلة.

**7) ثلاث واجهات برمجة نصية متوازية:** ExtendScript (868 رمزاً في
`ScriptLayerPPro*.dll`)، وQE DOM، وUXP (9 إضافات تعتمد 20 وحدة أصلية مثل
`dvascripting`, `dvauxpui`, `MediaCore.Backend`, `ExportSettings`).

**8) خط تظليل ضخم:** 267 ملف PTX (CUDA)، 271 حزمة OpenCL، 268 مجلد HLSL
(830 ‎.bo/.sig‎)، و836 كائن تظليل مُجمَّع.

**9) 57 نموذج تعلّم آلي** بصيغة `.mlem` (نسخ تلقائي بـ15 لغة، wav2vec، VAD،
كشف وجوه، AutoTone، تصنيف مشاهد...).

**10) تحذير تكامل مهم:** 6 ثنائيات لا تطابق توقيع Adobe الرقمي (تفاصيل في
[07-integrity.md](07-integrity.md)).

---

## حدود صريحة

- هذا التحليل **لا يتناول** آلية الترخيص/التفعيل، ولا يتضمن أي وسيلة لتجاوز
  الحماية أو تعديلها أو إعادة إنتاج أي تعديل موجود على الملفات.
- لا يوجد تفكيك للدوال (disassembly) ولا استخراج للمفاتيح أو الأسرار.
- النتائج تصف **البنية والواجهات وصيغ الملفات** لأغراض التعلّم والتوافقية
  والتوسيع المشروع (SDK، سكربتات، صيغ).
