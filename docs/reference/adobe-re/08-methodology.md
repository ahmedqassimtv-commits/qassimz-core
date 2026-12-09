# 08 — المنهجية والأدوات وإعادة الإنتاج

## 1. مبدأ العمل

تحليل **ساكن** (static) بلا تشغيل للبرنامج وبلا تفكيك للدوال. الهدف: استخراج
البنية والواجهات والصيغ من البيانات القابلة للقراءة، مع توثيق كل استنتاج بمصدره.

## 2. خطوات العمل

| # | الخطوة | الأداة | المخرج |
|---|---|---|---|
| 1 | جرد الملفات والمجلدات والأحجام | PowerShell | إحصاءات الامتدادات والمجلدات |
| 2 | فحص رؤوس PE لكل الثنائيات | `tools/pe_scan.py` (pefile) | `data/pe_scan.jsonl` + `.csv` |
| 3 | تجميع الاعتماديات والطبقات | `tools/aggregate.py`, `tools/layers.py` | `data/aggregate.json`, `layers.json`, `dependency_graph.{json,dot}` |
| 4 | استخراج السلاسل | `tools/strings.py` | `data/strings/*.txt` |
| 5 | تحليل الصيغ | `tools/formats_scan.py` | `data/formats.json` |
| 5ب | فك ترميز التصدير ومساحات الأسماء | `tools/exports.py` | `artifacts/exports_by_module.csv`, `exports_scopes.json` |
| 5ج | تحليل حزم UXP | `tools/uxp_scan.py` | `artifacts/uxp_plugins.csv`, `uxp_analysis.json` |
| 5د | مخطط ‎.prproj‎ الكامل | `tools/prproj_schema.py` | `artifacts/prproj_*.csv/json` |
| 6 | استخراج الحقائق المنقّاة | `tools/facts.py` | `artifacts/*.csv/txt/json` |
| 7 | توليد الرسوم | `tools/diagrams.py` | `diagrams/*.svg` |
| 8 | التحقق من التوقيعات | `Get-AuthenticodeSignature` | `07-integrity.md` |

## 3. إعادة التشغيل

```powershell
$py = "C:\Users\adred\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe"
cd "F:\adobe\Adobe\Adobe Premiere Pro 2025"

& $py _RE_Analysis\tools\pe_scan.py      . _RE_Analysis\data
& $py _RE_Analysis\tools\aggregate.py    .
& $py _RE_Analysis\tools\layers.py       .
& $py _RE_Analysis\tools\strings.py      .
& $py _RE_Analysis\tools\formats_scan.py . _RE_Analysis\data
& $py _RE_Analysis\tools\facts.py        .
& $py _RE_Analysis\tools\diagrams.py     .
```

المتطلبات: Python 3.12 + `pefile` (و`capstone` اختياري). لا شبكة مطلوبة.

## 4. مخرجات البيانات

| الملف | الحجم التقريبي | المحتوى |
|---|---|---|
| `data/pe_scan.jsonl` | ~27 MB | سجل كامل لكل ثنائي: أقسام، إنتروبيا، استيراد، تصدير، موارد، نسخة |
| `data/pe_scan.csv` | ~227 KB | ملخص جدولي |
| `data/aggregate.json` | ~12 KB | إحصاءات، PD B، أطراف خارجية |
| `data/layers.json` | ~9 KB | مستويات الوصول والمركزية |
| `data/dependency_graph.json` | ~506 KB | قائمة جوار كاملة |
| `data/dependency_graph.dot` | ~325 KB | رسم Graphviz |
| `data/formats.json` | ~103 KB | تحليل الصيغ |
| `data/strings/*.txt` | ~1 MB | سلاسل منقّاة لـ27 ثنائياً |
| `artifacts/plugins.csv` | ~110 KB | 557 إضافة |
| `artifacts/extendscript_dom_symbols.txt` | ~12 KB | 868 رمزاً |
| `artifacts/ml_models.csv` | ~8 KB | 57 نموذجاً |
| `artifacts/switches.txt`, `registry_keys.txt`, `urls.txt` | صغيرة | مفاتيح/سجل/روابط |

## 5. القيود (مهمة)

1. **لا تحليل ديناميكي**: لم يُشغَّل البرنامج، لذا لم تُلاحظ إلا الاعتماديات
   الساكنة (236 وحدة). الوحدات المحمّلة بـ`LoadLibrary` (853) تحتاج
   Procmon/ETW لتأكيدها.
2. **لا تفكيك**: لم تُحلَّل الدوال ولا الخوارزميات الداخلية (ترميز، تسلسل،
   ترخيص). الاستنتاجات عن السلوك مستمدة من الأسماء والبنى، لا من الكود المنفَّذ.
3. **لا PDB**: لا مطابقة رموز؛ أسماء الدوال الداخلية غير متاحة.
4. **السلاسل النصية ليست توثيقاً**: بعض الأسماء المستخرجة قد تكون معاملات أو
   مفاتيح توطين أو بقايا كود، وليست API عامة.
5. **الإصدار محدد**: 25.1.0.73 على Windows x64. الإصدارات الأخرى تختلف في
   `ClassID` وABI (خصوصاً `EffectMainExtra2`).
6. **الثنائيات معدّلة**: 6 ملفات لا تطابق توقيع Adobe؛ الاستنتاجات عنها محصورة
   في «ما تغيّر» وليس «كيف» أو «لماذا».
7. **حدود الأدوات**: `pefile` يقتطع التصديرات عند 8,192 افتراضياً؛ عولج ذلك
   بـ`max_symbol_exports=200000`. أي رقم 2^n في تقرير كهذا يجب التحقق منه
   من رأس PE مباشرة.

## 6. اعتبارات قانونية/أخلاقية

- التحليل الساكن للبنية والتوافقية (interoperability) مسموح في معظم
  jurisdictions، لكنه يخضع لاتفاقية ترخيص Adobe.
- **لم يُجرَ** أي تجاوز لحماية، ولا استخراج لمفاتيح، ولا تعديل لأي ملف، ولا
  إعادة توزيع لأي مكوّن.
- إن كان الهدف بناء أداة تجارية تعتمد على هذه الصيغ، راجع شروط Adobe SDK
  وواجهات UXP/CEP الرسمية قبل النشر.

## 7. أفكار لتوسيع التحليل

- تشغيل `Procmon` أثناء الإقلاع لالتقاط الـ853 وحدة الديناميكية وترتيبها.
- `API Monitor`/`x64dbg` لاعتراض `LoadLibrary`/`GetProcAddress` وبناء خريطة
  تحميل فعلية.
- تفكيك موجّه لـ`ImporterHost`/`ExporterHost` لاستخراج هياكل `imImporter`/
  `exExporterInfoRec` بدقة أعلى.
- تحليل `.prproj` عبر تعديل XML وإعادة الفتح لاختبار الحد الأدنى الصالح
  (minimal valid project) — طريقة عملية لفهم مخطط التسلسل.
- فحص `.mogrt` بتعديل `definition.json` فقط لقياس ما يقبله Premiere.
