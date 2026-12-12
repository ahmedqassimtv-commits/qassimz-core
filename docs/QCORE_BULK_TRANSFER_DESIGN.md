# QCore — تصميم مسار نقل البيانات الكبيرة (BULK-01)

وثيقة تصميم فقط (Order 50 Batch 0). لا كود في هذا التصميم، ولا تغيير في
أي ملف قائم. الهدف: تصميم مسار لنقل بيانات أكبر بكثير من حدود الـ IPC
الحالية، قبل أن يحتاجه أول تطبيق.

## القيود الملزمة

1. **الـ IPC wire format مجمّد.** لا تغيير في magic أو version أو ترتيب
   الحقول. كل تصميم هنا يعمل فوق الـ envelope الحالي بأنواع `type`
   جديدة فقط.
2. **لا dependency جديدة** في `vcpkg.json`.
3. **لا تغيير في bridge protocol version** (`kProtocolVersion = 1`).
4. **Windows x64 فقط**، بـ Win32 APIs مباشرة.
5. **كل مسار يدعم المسارات العربية** عبر الـ wide APIs
   (`CreateFileW`، `GetFileSizeEx`، `std::filesystem::path::wstring()`).

## القسم 1 — المشكلة بالأرقام

الحدود الحالية الثلاثة:

| الحد | القيمة | الثابت والمسار |
|---|---|---|
| رسالة bridge واحدة (UI ↔ host) | 64 KiB | `kMaxMessageBytes` — `engine/qcore-host/include/qcore/host/bridge.hpp:118` |
| IPC frame افتراضي (host ↔ worker) | 1 MiB | `kDefaultMaxFrameBytes` — `engine/qcore-ipc/include/qcore/ipc/protocol.hpp:38` |
| IPC frame حد صلب | 16 MiB | `kHardMaxFrameBytes` — `engine/qcore-ipc/include/qcore/ipc/protocol.hpp:39` |

حدود مصاحبة تضغط في الاتجاه نفسه: طابور الإخراج الافتراضي 4 MiB
بحد صلب 16 MiB (`kDefaultMaxOutboundBytes` / `kHardMaxOutboundBytes`،
`protocol.hpp:47-48`)، والطلبات المعلقة 64 افتراضيًا بحد صلب 1024
(`protocol.hpp:45-46`). تجاوز حد الـ frame يُرفض لكل رسالة على
حدة بـ `kIpcFrameTooLarge = 1003` (`protocol.hpp:117`) عند
`framing.cpp:118` و`framing.cpp:198`، وامتلاء طابور الإخراج
يُرفض بـ `kIpcOutboundFull = 1017`؛ أما `framing.cpp:67-71`
فهو `validate_ipc_options` — رفض لقيم الخيارات نفسها عند
الإنشاء، لا رفض لكل رسالة. لا حد يُقرَّب بصمت في أيٍّ من
المسارين.

ثلاث حالات استخدام واقعية بأحجامها التقريبية:

- **ملف خط (font)**: خط TTF/OTF مفرد 0.1–20 MB، ومجموعات TTC قد
  تصل إلى 100 MB وأكثر. أداة الخطوط تحتاج إرسال الملف إلى الـ worker
  للفحص أو التحويل وإرجاع نتيجة.
- **صورة مصدر لتوليد thumbnail**: ملفات RAW بين 20–100 MB، وPSD قد
  تتجاوز مئات الـ MB. الـ worker يولّد thumbnail صغيرًا، لكن المدخل
  نفسه كبير.
- **نتيجة فحص مجلد كبير**: قائمة ملفات لمجلد فيه 100 ألف ملف
  (اسم + حجم + تاريخ) تتجاوز عشرات الـ MB كـ JSON، قبل أي thumbnails
  مصاحبة.

الخلاصة: لا يوجد اليوم مسار مصمم لأيٍّ من هذه الأحجام؛ الـ frame
الصلب 16 MiB سقف مطلق، والـ bridge يفرض سقف 64 KiB على أي
نتيجة واحدة تُرجع عبره إلى الواجهة.

## القسم 2 — الخيارات الثلاثة، بمقارنة صريحة

### (أ) Chunked streaming فوق الـ IPC الحالي

أنواع جديدة فقط: `bulk.begin` / `bulk.chunk` / `bulk.end` للاتجاه
host → worker، ونموذج سحب (pull) للاتجاه العكسي: الـ host يطلب
`bulk.read {transfer_id, offset, length}` والـ worker يرد بقطعة
بيانات كـ response. كل قطعة frame واحد.

حجم القطعة مقيد بالحدود الفعلية لا بالحد الصلب: الـ
`worker_supervisor` لا يحدد حدود `ipc_options` اليوم
(`worker_supervisor.cpp:759-770` يضبط الدور والمهلات والـ pid
فقط)، فالـ channel يعمل بالافتراضي: `max_frame_bytes = 1 MiB`
(`kDefaultMaxFrameBytes`، `protocol.hpp:38`) وطابور إخراج
4 MiB (`kDefaultMaxOutboundBytes`، `protocol.hpp:47`). قطعة
أكبر من 1 MiB تُرفض اليوم بـ `kIpcFrameTooLarge` عند
`framing.cpp:118` و`:198`، وقطع متتابعة تملأ الطابور تُرفض
بـ `kIpcOutboundFull = 1017`.

من يرفع الحدود: مالكا إنشاء الـ channel عند الطرفين —
`worker_supervisor` عند الـ host ونقطة دخول الـ worker عند
الطرف الآخر — لأن حد الـ frame يُفحص عند المستقبِل، فرفع طرف
واحد لا يكفي. التصميم: ثوابت مشتركة جديدة في `protocol.hpp`
(بلا تغيير wire) ترفع `max_frame_bytes` إلى 4 MiB
و`max_outbound_bytes` إلى 16 MiB (الحد الصلب القائم) عند
إنشاء قناة قادرة على bulk. حجم القطعة ≤ 1 MiB، وبحد أقصى
4 قطع في الطيران لكل نقل: ≤ 4 MiB من ميزانية إخراج 16 MiB،
فيبقى هامش ≥ 12 MiB لترافيك التحكم (`worker.ping` ورسائل
الـ bridge) لا تزاحمه البيانات. `kIpcOutboundFull` يبقى خطأ
الضغط الصريح عند أي تجاوز.

- **Throughput المتوقع**: محدود بسرعة الـ named pipe وبنسخ كل قطعة
  مرتين على الأقل (تجهيز الـ envelope وكتابته). كافٍ لعشرات الـ MB،
  ومؤلم عند مئات الـ MB.
- **استهلاك الذاكرة**: قطعة واحدة في كل جهة (≤ 1 MiB بالتصميم
  أعلاه)، ثابت لا ينمو مع حجم النقل.
- **تأثيره على الـ pump thread**: كل قطعة تمر عبر الـ pump (هو مالك
  الـ channel)، فزمن نسخ القطع يتنافس مع رسائل التحكم؛ القطعة
  الكبيرة تؤخر `worker.ping` بمقدار زمن نسخها.
- **تعقيد التنفيذ**: متوسط — آلة حالة للنقل (ترتيب، إلغاء، استئناف
  عند موت الـ worker)، لكن بلا أي Win32 جديد.
- **سطح الهجوم الجديد**: الأصغر — لا handles جديدة. الخطر الأساسي
  إغراق (chunk flood) يُعالج بالـ quotas في القسم 7.

### (ب) Shared memory section

`CreateFileMappingW` على pagefile (بلا اسم، أو باسم عشوائي)، ثم
`DuplicateHandle` إلى الـ worker، والـ IPC يحمل descriptor صغيرًا
فقط (`transfer_id` + قيمة الـ handle عند الـ worker + الحجم).

- **Throughput المتوقع**: سرعة الذاكرة — لا نسخ عبر الـ pipe،
  والبيانات تُكتب مرة وتُقرأ مرة.
- **استهلاك الذاكرة**: حجم الـ section كاملًا يُحتسب على الـ commit؛
  نقل 500 MB يعني section بـ 500 MB ما لم يُقسَّم إلى نوافذ.
- **تأثيره على الـ pump thread**: شبه معدوم — الـ pump يتبادل
  descriptors فقط؛ الكتابة والقراءة على خيوط نقل مخصصة (القسم 5).
- **تعقيد التنفيذ**: عالٍ — دورة حياة الـ section، تنظيف عند موت
  الـ worker، نوافذ منزلقة للأحجام الكبيرة، والتحقق من الحجم قبل
  الـ mapping.
- **سطح الهجوم الجديد**: الـ worker يحصل على mapping قابل للقراءة
  (أو القراءة والكتابة) لذاكرة الـ host؛ worker مخترَق يستطيع
  إفساد البيانات أثناء النقل. لا أسماء قابلة للتخمين إذا كان الـ
  section بلا اسم ووصل بالـ duplication فقط.

### (ج) Duplication مباشر لـ file handle

الـ host يفتح الملف بـ `CreateFileW` بصلاحية قراءة فقط، ثم
`DuplicateHandle` إلى الـ worker بحد أدنى من الصلاحيات
(`FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE`)، فيقرأ
الـ worker الملف مباشرة بـ `ReadFile`/`GetFileSizeEx` دون أي نسخ
عبر الـ IPC.

- **Throughput المتوقع**: سرعة الـ page cache ونظام الملفات — صفر
  نسخ وسيط؛ أسرع خيار للمدخلات الملفية.
- **استهلاك الذاكرة**: buffers قراءة عند الـ worker فقط، بحجم
  يختاره هو؛ لا ذاكرة نقل عند الـ host.
- **تأثيره على الـ pump thread**: رسالة descriptor واحدة لكل نقل؛
  لا بيانات تمر بالـ pump.
- **تعقيد التنفيذ**: منخفض–متوسط — يتطلب عملية تكرار handle
  جديدة على `child_process` في qcore-ipc (لا accessor موجود
  اليوم، `process.hpp:129-175`) ينفّذها الـ pump thread مالك
  العملية الابنة (القسم 5)، ومتابعة الـ handles المفتوحة حتى
  إغلاقها أو موت الـ worker.
- **سطح الهجوم الجديد**: الـ worker يقرأ بالضبط الملف الذي اختاره
  الـ host (قدرة محدودة النطاق، أقل صلاحية ممكنة)، لكن الـ handle
  المكرر **لا يمكن سحبه** بعد منحه: الـ worker يستطيع الاستمرار في
  القراءة حتى يغلقه أو يموت. والملف قد يتغير تحت القراءة
  (TOCTOU) ما لم يُفتح بقيود مشاركة مناسبة ويُوثَّق ذلك.

### جدول المقارنة

| المعيار | (أ) Chunked | (ب) Shared memory | (ج) File handle |
|---|---|---|---|
| Throughput | سرعة pipe + نسخ | سرعة ذاكرة | سرعة page cache |
| ذاكرة | قطعة واحدة | حجم section | buffers قراءة فقط |
| pump thread | يحمل البيانات | descriptors فقط | descriptor واحد |
| تعقيد | متوسط | عالٍ | منخفض–متوسط |
| سطح هجوم | لا handles | mapping ذاكرة | قراءة ملف مختار، بلا سحب |
| يصلح لنتائج في الذاكرة | نعم | نعم (الأفضل) | لا (يحتاج ملفًا) |
| يصلح لمدخلات ملفية | نعم ببطء | نعم بنسخ أولي | نعم (الأفضل) |

## القسم 3 — التوصية

- **المسار الأساسي: (ج) file handle duplication للمدخلات الملفية** —
  لأنه الوحيد بلا نسخ وبلا ذاكرة نقل عند الـ host، وصلاحيته محصورة
  في ملف واحد اختاره الـ host.
- **المسار الثانوي: (ب) shared memory للنتائج المنتَجة في الذاكرة** —
  لأن thumbnails وقوائم الفحص لا توجد كملفات أصلًا، وكتابتها إلى
  ملف مؤقت لمجرد النقل هدر وخطوة زائدة.
- **(أ) chunked يبقى fallback** — لأنه يعمل حتى لو تعذّر الـ
  duplication (صلاحية العملية الابنة)، ويكفي للأحجام القريبة من
  حد الـ frame.

## القسم 4 — نقطة القرار الأمنية التي يجب ألا تُتجاوَز بصمت

الوضع الحالي: الـ worker peer مُصرَّح له بلا شيء.
`default_authorizer` بقوائم allowlists فارغة تمامًا
(`engine/qcore-ipc/include/qcore/ipc/auth.hpp:141-147`،
`engine/qcore-ipc/src/auth.cpp:45-62`)، والـ channel يستخدمه
افتراضيًا (`channel.cpp:195`). فالـ worker لا يستطيع استدعاء أي
request type على الـ host ولا إرسال أي event.

**قرار المالك المسجّل (2026-12-06) — الخيار 2**: يُسمح بحدث
واحد فقط من الـ worker إلى الـ host لتقدّم BULK-01:
`bulk.progress`. هذا قرار المالك المسجّل، لا اختيار المصمم،
وأي صياغة أقدم تخالفه ملغاة.

قواعد القرار:

1. **حدث (event) فقط، لا طلب (request)**: الـ worker يبقى غير
   قادر على استدعاء أي API على الـ host؛ `bulk.progress` حدث
   في اتجاه واحد لا يردّ عليه الـ host.
2. **allowlist الطلبات تبقى فارغة تمامًا**: لا يتغير
   `worker_allowlist` إطلاقًا.
3. **النوع الوحيد المسموح** من أحداث الـ worker هو
   `bulk.progress` بالضبط (قائمة أحداث من عنصر واحد في
   `worker_event_allowlist`)؛ أي نوع حدث آخر يُرفض.
4. **الـ payload كائن JSON فقط** (لا arrays — بارسر الـ bridge
   يرفضها أصلًا، `engine/qcore-json/src/json.cpp:214`).
   المخطط الدقيق (ORDER 53) — ستة حقول بالضبط، لا حقول
   اختيارية غير مذكورة هنا:
   - `transfer_id`: سلسلة يولّدها الـ host، حد أقصى 64 حرفًا،
     ASCII-safe، بلا أي دلالة مسار (path semantics).
   - `job_id`: سلسلة معروفة عند الـ host، حد أقصى 64 حرفًا.
   - `seq`: عدد صحيح غير سالب، متزايد باطراد لكل نقل،
     ومحدود (bounded).
   - `phase`: قيمة من enum ثابت فقط: `opening`، `reading`،
     `writing`، `finalizing`.
   - `bytes_done`: عدد صحيح، `0 <= bytes_done <= bytes_total`.
   - `bytes_total`: عدد صحيح، يطابق حجم النقل المسجل عند
     الـ host بالضبط.
   يُرفض الحدث عند: حقل ناقص، نوع خاطئ، قيمة غير صحيحة
   (non-integer)، حقل زائد غير مذكور، أو قيمة `phase`
   غير معروفة.
5. **محظور في الـ payload**: مسارات ملفات، handles، أسماء
   ملفات، نص من المستخدم، أو أي تعليمات قابلة للتنفيذ —
   أرقام ومعرّفات فقط.
6. **الرفض عند الـ host**: يُرفض الحدث إذا كان `transfer_id`
   غير معروف، أو `seq` غير متزايد باطراد، أو `bytes_done`
   متناقصًا، أو `bytes_done > bytes_total`، أو `bytes_total`
   مخالفًا للسجل (التعديل الأمني أدناه).
7. **Rate-limit/coalescing**: الـ host يجمع أحداث التقدم
   ويحدّث الواجهة بحد أقصى 10 تحديثات في الثانية لكل نقل؛
   أحداث أسرع من ذلك تُدمج (آخر قيمة تفوز) ولا تحجب الـ pump
   thread أبدًا — معالج الحدث عمله ثابت وصغير (تحقق + تحديث
   سجل)، وأي عمل واجهة يخرج من الـ pump عبر الـ mailbox.
8. **best-effort**: فشل أحداث التقدم لا يوقف النقل أبدًا؛
   التقدم للواجهة فقط، وحالة النقل الحقيقية عند الـ host من
   مسار البيانات نفسه.

**ما هو عمل تنفيذي جديد فعلًا (ORDER 53 — بلا مبالغة):**
أنابيب أحداث الـ worker→host موجودة أصلًا في المحرك:
`channel::send_event` (`channel.hpp:266`) يرسل، والـ
`channel::process_event` الوارد يصرّح عبر الـ authorizer ثم
ينادي `router_->deliver_event` (`channel.cpp:1160-1171`)،
والـ router عنده `subscribe` و`deliver_event`
(`router.hpp:101`، `router.hpp:111`). ما لا يوجد اليوم هو
`worker_event_allowlist` غير فارغة ومشترك (subscriber) —
لذلك كل حدث من الـ worker يُسقَط اليوم مع تحذير
(`ipc: unauthorized event rejected`). فتح المسار هو: عنصر
واحد في الـ allowlist + استدعاء `subscribe` واحد + تحقق
وتجميع (validation/coalescing) عند الـ host + توصيل الـ
supervisor. وصراحةً: **لا يوجد أي مسار مباشر من الـ worker
إلى الواجهة** — الـ host يستقبل الحدث، يتحقق منه، يجمّعه،
وعندها فقط قد يبث تقدم واجهة صغيرًا عبر الـ bridge.

**التعديل الأمني للمالك (أحمد، 2026-12-06) — الـ host هو
السلطة الوحيدة لحدود النقل والحجم المتوقع:**

1. ثابت واحد عند الـ host للحد الأقصى لحجم النقل هو مصدر
   الحقيقة الوحيد. **قرار المالك (أحمد، 2026-12-06) يقفل
   الـ OWNER-PENDING**: الحد الأقصى المنطقي لنقل واحد في v1
   هو **2 GiB = 2,147,483,648 بايت بالضبط**، يُعرَّف مرة
   واحدة عند الـ host (`kBulkMaxTransferBytes`) بنوع
   `uint64_t`. قواعد الحد:
   - أنواع الحجم والـ offset ‏64-bit من أول المسار لآخره؛
     ممنوع أي قيمة وسيطة signed 32-bit.
   - 2 GiB بالضبط مسموح؛ أي قيمة أعلى تُرفض صراحةً
     (`kBulkTooLarge`) — ممنوع clamp.
   - يُفحص الحد **قبل** تكرار الـ file handle أو إنشاء أو
     اعتماد أي shared-memory mapping.
   - هذا حد حجم منطقي، لا إذن بحجز 2 GiB رام: تخصيص
     الـ shared memory يبقى خاضعًا لـ quota الذاكرة المنفصل
     المملوك للـ host (القسم 7).
   - حد منتج في v1، لا حد دائم في الـ protocol؛ قابل
     للمراجعة بعد قياسات استخدام حقيقية.
   - لا يدّعي تغطية كل ملفات الصور الممكنة: ملفات PSB أو
     TIFF أو غيرها الأكبر من الحد ترجع خطأ unsupported-size
     صريحًا (`kBulkTooLarge`) ولا تُعالج جزئيًا بصمت.
2. عند إنشاء النقل يسجّل الـ host قيمة `bytes_total`
   المصرّح بها: لمدخل ملفي من الـ file handle المفتوح عند
   الـ host (`GetFileSizeEx`)، ولناتج shared memory من حجم
   الـ mapping الذي خصّصه الـ host أو اعتمده.
3. كل حدث `bulk.progress` يجب أن يشير إلى سجل نقل موجود
   عند الـ host.
4. `bytes_total` في الحدث يجب أن **يطابق** القيمة المسجلة
   عند الـ host بالضبط — لا يكفي أن يكون أقل من الحد
   الأقصى.
5. يُرفض أي `bytes_total` ناقص أو متغيّر أو مختلف أو فوق
   الحد.
6. الـ worker يبلّغ التقدّم فقط؛ لا يستطيع إعلان حجم النقل
   ولا تكبيره.

كل نقل ما عدا حدث التقدم يبدأ من الـ host كما كان: الـ host
يفتح الملف أو ينشئ الـ section، يكرر الـ handle، ويرسل
descriptor كـ request؛ والبيانات العائدة تصل كـ response
لطلب host (`bulk.read`) أو عبر section أنشأه الـ host.
لا مسار يستطيع فيه الـ worker أن يبدأ نقلًا أو يطلب بيانات
لم يعرضها الـ host.

## القسم 5 — الـ pump thread

الـ pump thread الواحد يملك الـ channel والـ transport والـ router
والـ job object والعملية الابنة طوال حياتها
(`engine/qcore-host/include/qcore/host/worker_supervisor.hpp:12-15`).
نقل 500 MB لا يجوز أن يحجب هذا الخيط، لذلك:

- **مستوى البيانات خارج الـ pump في المسارين الأساسي والثانوي**:
  خيط نقل مخصص عند الـ host (transfer thread) يملك فتح
  الملفات، كتابة الـ sections، وقراءة النتائج. الـ pump يتبادل
  envelopes تحكم صغيرة فقط عبر الـ mailbox القائم (`call()`
  وcallbacks على الـ pump كما اليوم). مسار الـ fallback
  (chunked، الخيار أ) استثناء معلن من هذه القاعدة: كل chunk
  يمر بالـ pump بطبيعته لأنه مالك الـ channel، ويُحدّ أثره
  بحجم القطعة (≤ 1 MiB) وعدد القطع في الطيران (القسم 2أ)،
  لا بإخراجه من الـ pump.
- **من ينادي `DuplicateHandle`**: الـ pump thread نفسه، لأنه
  مالك العملية الابنة وhandleها
  (`worker_supervisor.hpp:12-15`)؛ لا استخدام cross-thread
  للـ child handle. الـ transfer thread يفتح الملف (handle
  عند الـ host يملكه هو)، ثم يطلب عبر الـ mailbox من الـ pump
  تكراره إلى الـ worker بصلاحيات القراءة الدنيا؛ الـ pump
  ينفّذ `DuplicateHandle` ويعيد قيمة الـ handle عند الـ
  worker، فيرسل الـ transfer thread الـ descriptor عبر
  `call()` كالمعتاد. اليوم لا يوجد أي وصول إلى handle العملية
  الابنة: سطح `child_process` هو
  `launch/pid/wait_for_exit/is_running/terminate/close` فقط
  (`engine/qcore-ipc/include/qcore/ipc/process.hpp:129-175`).
  إضافة عملية تكرار على `child_process` (تُبقي الـ handle
  الخام محبوسًا داخل qcore-ipc) تغيير في موديول qcore-ipc،
  ومذكورة في قائمة ملفات التنفيذ أدناه.
- **ملكية الـ buffer**: الـ transfer thread يملك الـ section أو
  buffer التجميع من الإنشاء حتى تأكيد `bulk.end` من الـ worker أو
  الإلغاء؛ التحرير يحدث على الخيط نفسه (unmap + إغلاق handles)
  بعد التأكيد، ولا يشارك الـ pump في الملكية.
- **سجل النقلات**: كل نقل مقيد بـ `transfer_id` وبجيل الـ worker
  (generation) الذي بدأ معه. عند موت الـ worker وإعادة تشغيله
  يتقدم الجيل، فتفشل كل نقلات الجيل السابق صراحة وتُحرَّر مواردها.
- **موت الـ worker في منتصف نقل**: الـ channel يُغلق، فيفشل النقل
  برمز صريح (القسم 7)، وتُغلق الـ handles عند الـ host، ويُحرَّر
  الـ section. النتائج الجزئية لا تُقدَّم كاملة أبدًا: النتائج
  الملفية تُكتب إلى ملف مؤقت ولا تُعاد تسميتها إلى اسمها النهائي
  إلا بعد `bulk.end` ناجح. موت الـ worker يقتل handlesه تلقائيًا
  (job object kill-on-close)، فلا تسريب عند الـ worker.

ملفات يتطلبها التنفيذ (تُذكر حتى لا يُفترض أنها موجودة اليوم):

- `engine/qcore-ipc/include/qcore/ipc/process.hpp` +
  `process_win32.cpp`: عملية تكرار handle على `child_process`
  (تغيير موديول qcore-ipc؛ لا accessor خام للـ handle).
- `engine/qcore-ipc/include/qcore/ipc/protocol.hpp`: ثوابت
  حدود bulk المشتركة ورموز أخطاء bulk (القسم 7) — بلا تغيير
  في الـ wire format.
- `engine/qcore-host/src/worker_supervisor.cpp`: ضبط حدود
  `ipc_options` عند إنشاء الـ channel، وطلب التكرار عبر
  الـ mailbox على الـ pump thread، وسجل النقلات بأجيالها،
  وتمرير `worker_event_allowlist = {"bulk.progress"}` وحده
  (قرار المالك، القسم 4؛ قائمة الطلبات تبقى فارغة).
- نقطة دخول الـ worker: ضبط حدود `ipc_options` نفسها،
  ومعالجات أنواع `bulk.*` الجديدة.
- `engine/qcore-host/src/webview.cpp`: اعتراض
  `WebResourceRequested` لبادئة `/results/` (القسم 6).

## القسم 6 — طريق العودة إلى الواجهة

الـ bridge محدود بـ 64 KiB، فلا يمكن إرجاع صورة عبره. الخيارات:

- **ملف مؤقت + `file://`**: مرفوض. سياسة التنقل
  (`is_navigation_allowed`، `security.cpp:72-109`، قاعدة
  §7 rule 2) تحكم التنقل الرئيسي فقط: تسمح بـ
  `https://<allowed_host>/*` وترفض ما عداه. تحميل الموارد
  الفرعية (`<img>` وغيرها) ليس تنقلًا ولا تحكمه هذه السياسة؛
  تحكمه خدمة الـ virtual host واعتراض `WebResourceRequested`.
  طلب `file://` فرعي لا يقع تحت الـ host المُعَيَّن فلا يُخدَم
  بأيٍّ منهما، وتعريض مسارات ملفات خام للـ renderer يسرّب
  بنية نظام الملفات بلا داعٍ.
- **الـ virtual host الحالي**: الـ UI تُقدَّم فقط عبر
  `SetVirtualHostNameToFolderMapping` على مجلد `ui/`
  (`webview.cpp:782-810`)، بـ CORS مرفوض. كتابة النتائج داخل مجلد
  `ui/` نفسه تخلط المحتوى المشحون ببيانات المستخدم، وتربط النتائج
  بمجلد exe-relative.
- **اعتراض `WebResourceRequested` (المقترح)**: الـ host يعترض
  طلبات الموارد الفرعية
  `https://<allowed_host>/results/<transfer_id>` ويبث
  البايتات من الـ section أو من ملف النتيجة المؤقت مباشرة. يبقى
  الـ mapping الواحد كما هو، والموارد الفرعية تحت نفس الـ host
  المُعَيَّن فتمر الصور كـ `<img>` عادية، والـ bridge يحمل الـ
  URL والبيانات الوصفية فقط (أقل من 64 KiB). الاعتراض يقتصر
  على بادئة `/results/` وبمعرّفات نقل معروفة عند الـ host؛ أي
  معرّف مجهول يُرفض. هذا الطريق **UNCOVERED** اليوم (لا واجهة
  GUI في CI). Not required to approve BULK-01 design, but
  blocks the first image-viewer UI implementation until covered
  by a Windows smoke test or explicit owner exception. ولا
  تعبر أي بكسلات الـ bridge في أي حال: الـ bridge يحمل الـ
  URL والبيانات الوصفية فقط، والبايتات تصل الـ renderer عبر
  اعتراض الموارد الفرعية وحده.

**عقد مجمَّد عند E0 (2026-12-12).** ما فوق لم يبق اتجاهًا مقترحًا: القواعد
الأربع التالية هي العقد الذي تُجمَّد عليه الواجهة، وأي تغيير فيها تغيير في
واجهة مجمَّدة يُسجَّل في السجل.

- **البادئة**: تُخدَم الموارد الفرعية تحت `https://<allowed_host>/results/`
  وحدها، ولا يُخدَم أي مسار خارجها ولو كان تحت نفس الـ host.
- **المعرّف**: كل `transfer_id` يجب أن يكون مسجَّلًا عند الـ host قبل الطلب.
  معرّف مجهول أو منتهٍ أو ملغى يُرفض بـ 404 بلا جسم، ولا تُقدَّم أي بايتات.
  الـ host لا يخدم ملفًا لم يسجّله، ولا يشتق مسارًا من الـ URL.
- **نوع المحتوى**: يعلنه الـ host من سجل النقل (مثل `image/png`)، لا من امتداد
  ملف ولا من ترويسة يرسلها الـ renderer.
- **لا بكسلات عبر الـ bridge في أي اتجاه**: الـ bridge يحمل الـ URL والبيانات
  الوصفية فقط، والبايتات تصل الـ renderer عبر الاعتراض وحده. الرسالة التي تحمل
  الـ URL (`host.result_ready`) معرَّفة بعقدها الكامل في `docs/ENGINE_API.md`،
  ومجمَّدة هناك بالتاريخ نفسه.

**التنفيذ عمل E1، مسجَّل في REG-235 بتقدير يومين.** أغلبه توصيل استجابة
WebView2 (`CreateWebResourceResponse` ودورة حياة `IStream`) لا فحوص الأمان،
وهذه هي النقطة التي تفاجئ من يلتقطه. حتى ينفَّذ تبقى الحالة كما هي: غير منفَّذ،
ولا تبدأ الواجهة الأولى التي تعرض إطارًا قبله. عقد مجمَّد بلا تنفيذ مقصود:
الاسم غير مسجَّل في الـ allowlist، فطلبُه من الصفحة يُرفض بـ `unknown_type`
بدل أن يجيب بسلوك وهمي.

## القسم 7 — الحدود والفشل

كل تجاوز يُرفض صراحة ولا يُقرَّب بصمت — نفس قاعدة max frame
الحالية: قيمة خيار خارج `[1, 16 MiB]` تُرفض عند الإنشاء
(`validate_ipc_options`، `framing.cpp:67-71`)، وframe متجاوز
للحد يُرفض لكل رسالة بـ `kIpcFrameTooLarge`
(`framing.cpp:118` و`:198`).

| الحد | القيمة المقترحة | سلوك التجاوز |
|---|---|---|
| أقصى حجم نقل واحد (v1) | `kBulkMaxTransferBytes = 2 GiB` (2,147,483,648 بايت، `uint64_t` عند الـ host؛ قرار المالك 2026-12-06) | رفض صريح قبل تكرار الـ handle أو إنشاء الـ mapping؛ 2 GiB بالضبط مسموح، الأعلى مرفوض بلا clamp |
| نقلات متزامنة | 2 عند الـ host كحد أقصى إجمالي، وبحد أقصى واحدة في كل اتجاه — **قرار المالك (6 ديسمبر 2026)** | رفض أي طلب ثالث (أو ثانٍ في اتجاه مشغول) بـ `kBulkQuotaExceeded` فورًا، لا انتظار ولا طابور صامت |
| quota ذاكرة الـ sections | 256 MiB إجمالي commit — **قرار المالك (6 ديسمبر 2026)** | رفض إنشاء section جديد |
| حجم section واحد | 64 MiB (نوافذ منزلقة لما فوقه) — **قرار المالك (6 ديسمبر 2026)** | تقسيم نوافذ، لا section أكبر |
| مهلة خمول نقل | 30 ثانية — **قرار المالك (6 ديسمبر 2026)** | إلغاء وتحرير |

الأربعة أعلاه قرارات مالك معتمدة لـ v1 بتاريخ 6 ديسمبر
2026 (كانت مقترحات OWNER-PENDING وحسمها المالك)؛ حد 2 GiB
قرار مالك معتمد أسبق ولا يتغير هنا.

**مهلة الخمول (ORDER 53):** تُقاس على نشاط النقل الذي
يلاحظه الـ host نفسه، لا على أحداث تقدم الواجهة. النشاط
يعني: نافذة قراءة أو كتابة مكتملة، أو استخدام descriptor
مُقَرّ به (acknowledged)، أو تسليم section مكتمل. حدث
`bulk.progress` مرفوض أو مُسقَط لا يجوز أبدًا أن يلغي نقلًا
نشطًا في ما عداه؛ أحداث تقدم الواجهة best-effort ولا
تُصفِّر مهلة الخمول ولا تتحكم في عمر النقل.

رفض حدث `bulk.progress` (القسم 4) يعني إسقاط الحدث وتسجيله
فقط — لا يفشل النقل ولا يغيّر حالته؛ التقدم best-effort
للواجهة، وحالة النقل عند الـ host من مسار البيانات.

رموز خطأ مقترحة في نطاق IPC الحالي (1000+)، بعد آخر رمز مستخدم
1018 (`protocol.hpp:115-132`)، ومعها رموزها النصية التي تحملها
حمولات ردود الخطأ على نمط `kCode*` القائم
(`protocol.hpp:134-152`):

| الرمز الرقمي | الرمز النصي | المعنى |
|---|---|---|
| `kBulkTooLarge = 1019` | `kCodeBulkTooLarge = "bulk_too_large"` | حجم النقل فوق 2 GiB (حد v1؛ unsupported-size صريح، بلا clamp) |
| `kBulkQuotaExceeded = 1020` | `kCodeBulkQuotaExceeded = "bulk_quota_exceeded"` | quota الذاكرة أو التزامن ممتلئة |
| `kBulkPeerGone = 1021` | `kCodeBulkPeerGone = "bulk_peer_gone"` | مات الـ worker أو انقطع أثناء النقل |
| `kBulkCancelled = 1022` | `kCodeBulkCancelled = "bulk_cancelled"` | أُلغي النقل (مستخدم أو مهلة خمول) |
| `kBulkInvalidDescriptor = 1023` | `kCodeBulkInvalidDescriptor = "bulk_invalid_descriptor"` | descriptor مجهول أو handle غير صالح |
| `kBulkIoFailed = 1024` | `kCodeBulkIoFailed = "bulk_io_failed"` | فشل قراءة/كتابة ملف أو section |

## القسم 8 — خطة الاختبار

القاعدة سارية: لا كود Win32 يُدمَج بلا اختبار يُنفِّذه فعليًا على
Windows CI. «منفَّذ» يعني اختبارًا يعمل في CI على الـ worker
الحقيقي؛ «جزئي» يعني seam مسمّى يغطي المنطق دون الـ Win32 الحقيقي؛
«غير منفَّذ» يُعلن صراحة ولا يُسمى مختبرًا.

قاعدة اختبار التقدّم (قرار المالك، القسم 4): تُفضَّل اختبارات
deterministic على الـ queue والـ rate-limit/coalescing (حالات
مُدخلة ونتائج محسوبة، بلا assertions زمنية ضيقة)، مع اختبار
تكامل واحد على Windows CI يثبت أن flood من `bulk.progress` لا
يجوّع رسالة تحكم، بمهلة واسعة موثّقة في الاختبار نفسه. أي
timeout في هذه الاختبارات فشل صريح — لا skip، لا retry صامت،
ولا seam يخفيه.

قيود تنفيذ خطة الاختبار (ORDER 53):

- اختبار 500 MB على Windows CI يستخدم ملفًا مؤقتًا مولّدًا
  وhash متدفقًا (streaming)، لا buffer بذاكرة 500 MB أبدًا.
- اختبارات حدود 2 GiB تستخدم size seam أو ملفًا sparse،
  لا تخصيصًا حقيقيًا بحجم 2 GiB أبدًا.
- اختبارات مهلة الخمول تستخدم fake clock أو seam مهلة
  قصيرة مضبوطة، لا انتظارًا حقيقيًا 30 ثانية لكل اختبار.
- يبقى اختبار تكامل flood واحد بالضبط على Windows CI
  بمهلة واسعة موثّقة؛ أي timeout فشل — لا skip ولا retry
  أبدًا.

| البند | الحالة | كيف |
|---|---|---|
| نقل ناجح 500 MB | منفَّذ على Windows CI | ملف مولّد في temp، نقل كامل، مقارنة hash عند الطرفين |
| موت الـ worker في المنتصف | منفَّذ على Windows CI | قتل العملية أثناء النقل؛ توقع `kBulkPeerGone` وتحرير الموارد وعدم تقديم نتيجة جزئية |
| تجاوز الحد (2 GiB / quota) | منفَّذ (unit + CI) | رفض صريح قبل أي بايت وقبل تكرار الـ handle أو إنشاء الـ mapping؛ حد منخفض عبر seam للاختبار |
| حدود 2 GiB | منفَّذ (unit) | 2 GiB−1 مقبول؛ 2 GiB بالضبط مقبول؛ 2 GiB+1 مرفوض بـ `kBulkTooLarge`؛ overflow أو تحويل سالب إلى unsigned مرفوض (لا clamp في أي حالة) |
| نقلان متزامنان | منفَّذ على Windows CI | نقلان باتجاهين متعاكسين؛ كلاهما يكتمل بلا خلط بيانات؛ طلب ثالث أثناءهما يُرفض بـ `kBulkQuotaExceeded` |
| إلغاء في المنتصف | منفَّذ على Windows CI | إلغاء host لنقل جارٍ؛ توقع `kBulkCancelled`، تحرير الـ section والـ handles، وعدم تقديم نتيجة جزئية |
| مهلة خمول 30 ثانية | منفَّذ على Windows CI | worker متوقف عن التقدم (seam إيقاف)؛ النقل يُلغى بعد المهلة ويُحرَّر، والـ pump يبقى حيًا (`worker.ping` يرد) |
| نافذة منزلقة فوق 64 MiB | منفَّذ على Windows CI | نقل 500 MB عبر نوافذ 64 MiB؛ hash مطابق، وصحة البيانات عند حدود النوافذ بالضبط |
| مسار عربي | منفَّذ على Windows CI | ملف داخل مجلد باسم عربي عبر wide APIs؛ نقل وقراءة ناجحان |
| descriptor غير صالح | جزئي (seam) | unit tests على التحقق من الـ descriptor؛ الـ handle الحقيقي التالف لا يُصنع في CI |
| الـ pump لا يُحجب | منفَّذ على Windows CI (تكامل) | أثناء نقل 500 MB، رسائل التحكم (`worker.ping`) تصل وتُجاب داخل مهلة واسعة موثّقة في الاختبار؛ أي timeout = فشل، لا skip ولا retry |
| `bulk.progress` صالح يُقبل | منفَّذ (unit + CI) | حدث مطابق للسجل (transfer معروف، seq متزايد، bytes_total مطابق) يحدّث حالة التقدم عند الـ host |
| نوع حدث غير معروف يُرفض | منفَّذ (unit + CI) | أي نوع حدث من الـ worker غير `bulk.progress` يُرفض عند الـ authorizer؛ طلبات الـ worker تبقى مرفوضة كلها |
| progress لـ transfer مجهول يُرفض | منفَّذ (unit) | `transfer_id` بلا سجل عند الـ host → الحدث يُسقَط ويُسجَّل، النقلات القائمة لا تتأثر |
| `bytes_done` متناقص يُرفض | منفَّذ (unit) | seq متزايد مع bytes_done أقل من السابق → إسقاط الحدث |
| `bytes_done > bytes_total` يُرفض | منفَّذ (unit) | إسقاط الحدث؛ الحالة المسجلة لا تتقدم |
| `bytes_total` مخالف للسجل يُرفض | منفَّذ (unit) | قيمة مختلفة عن المسجلة عند الـ host (أكبر أو أصغر أو متغيرة بين الأحداث) → إسقاط؛ الـ worker لا يستطيع إعلان الحجم ولا تكبيره |
| coalescing/rate-limit | منفَّذ (unit، deterministic) | دفعة أحداث محسوبة العدد داخل نافذة واحدة → تحديثات واجهة ≤ 10/ثانية، آخر قيمة تفوز، بلا assertions زمنية ضيقة |
| flood لا يجوّع التحكم | منفَّذ على Windows CI (تكامل) | flood من `bulk.progress` أثناء نقل؛ رسالة تحكم (`worker.ping`) تصل وتُجاب داخل مهلة واسعة موثّقة في الاختبار؛ أي timeout = فشل، لا skip ولا retry |
| طريق العودة للواجهة (`WebResourceRequested`) | عقد مجمَّد عند E0 (2026-12-12)، التنفيذ مؤجَّل إلى E1 (REG-235، يومان) | واجهة GUI لا تعمل في CI؛ الفحص اليدوي على جهاز المالك هو ما يغطيه بعد التنفيذ. Not required to approve BULK-01 design, but blocks the first image-viewer UI implementation until covered by a Windows smoke test or explicit owner exception. |

## القسم 9 — ما لا يغطيه هذا التصميم

صراحةً، حتى لا يُفترَض وجودها:

- **لا updater**: لا تنزيل تحديثات ولا توقيع حزم ولا تطبيقها.
- **لا شبكة**: لا نقل عبر الشبكة، لا HTTP، لا sockets خارج الـ
  named pipe القائم.
- **لا graphics**: لا rendering ولا مشاركة أسطح GPU؛ الصور بيانات
  بايتات فقط هنا.
- **لا media**: لا تشغيل صوت/فيديو ولا streaming وسائط؛ النقل
  ملفات وbuffers مكتملة، لا تدفقات حية.
