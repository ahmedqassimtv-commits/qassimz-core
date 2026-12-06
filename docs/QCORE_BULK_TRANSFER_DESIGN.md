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

**هذا التصميم لا يتطلب فتح الـ allowlist.** كل نقل يبدأ من الـ host:
الـ host يفتح الملف أو ينشئ الـ section، يكرر الـ handle، ويرسل
descriptor كـ request من نوع جديد؛ والبيانات العائدة (نتائج
الـ worker) تصل إما كـ response لطلب host (`bulk.read`) أو عبر
section أنشأه الـ host وطلب ملأه. لا يوجد أي مسار يستطيع فيه
الـ worker أن يبدأ نقلًا أو يطلب بيانات لم يعرضها الـ host.

سطر القرار للمالك — اختر واحدًا:

- **الخيار 1 (التصميم كما هو)**: تبقى allowlists فارغة؛ لا events
  تقدم (progress) من الـ worker، والتقدم يُستنتج عند الـ host من
  طلبات `bulk.read` المتتابعة.
- **الخيار 2**: فتح allowlist أحداث بحد أدنى نوع واحد
  (`bulk.progress`) بضمانات: مقيد بـ `transfer_id` نشط، حد معدل
  صريح، وبلا أي سلطة على البيانات (أرقام تقدم فقط، تُتجاهل إن
  خالفت حالة النقل عند الـ host).

القرار للمالك، ولا يُنفَّذ الخيار 2 دون أمر صريح.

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
  الـ mailbox على الـ pump thread، وسجل النقلات بأجيالها.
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
  معرّف مجهول يُرفض.

تنفيذ الاعتراض يحتاج أمره الخاص؛ هذا القسم يثبّت الاتجاه فقط.

## القسم 7 — الحدود والفشل

كل تجاوز يُرفض صراحة ولا يُقرَّب بصمت — نفس قاعدة max frame
الحالية: قيمة خيار خارج `[1, 16 MiB]` تُرفض عند الإنشاء
(`validate_ipc_options`، `framing.cpp:67-71`)، وframe متجاوز
للحد يُرفض لكل رسالة بـ `kIpcFrameTooLarge`
(`framing.cpp:118` و`:198`).

| الحد | القيمة المقترحة | سلوك التجاوز |
|---|---|---|
| أقصى حجم نقل واحد | 2 GiB (حد صلب) | رفض قبل البدء |
| نقلات متزامنة | 2 عند الـ host كحد أقصى إجمالي، وبحد أقصى واحدة في كل اتجاه | رفض أي طلب ثالث (أو ثانٍ في اتجاه مشغول) بـ `kBulkQuotaExceeded` فورًا، لا انتظار ولا طابور صامت |
| quota ذاكرة الـ sections | 256 MiB إجمالي commit | رفض إنشاء section جديد |
| حجم section واحد | 64 MiB (نوافذ منزلقة لما فوقه) | تقسيم نوافذ، لا section أكبر |
| مهلة خمول نقل | 30 ثانية بلا تقدم | إلغاء وتحرير |

رموز خطأ مقترحة في نطاق IPC الحالي (1000+)، بعد آخر رمز مستخدم
1018 (`protocol.hpp:115-132`)، ومعها رموزها النصية التي تحملها
حمولات ردود الخطأ على نمط `kCode*` القائم
(`protocol.hpp:134-152`):

| الرمز الرقمي | الرمز النصي | المعنى |
|---|---|---|
| `kBulkTooLarge = 1019` | `kCodeBulkTooLarge = "bulk_too_large"` | حجم النقل فوق الحد الصلب |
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

| البند | الحالة | كيف |
|---|---|---|
| نقل ناجح 500 MB | منفَّذ على Windows CI | ملف مولّد في temp، نقل كامل، مقارنة hash عند الطرفين |
| موت الـ worker في المنتصف | منفَّذ على Windows CI | قتل العملية أثناء النقل؛ توقع `kBulkPeerGone` وتحرير الموارد وعدم تقديم نتيجة جزئية |
| تجاوز الحد (2 GiB / quota) | منفَّذ (unit + CI) | رفض صريح قبل أي بايت؛ حد منخفض عبر seam للاختبار |
| نقلان متزامنان | منفَّذ على Windows CI | نقلان باتجاهين متعاكسين؛ كلاهما يكتمل بلا خلط بيانات؛ طلب ثالث أثناءهما يُرفض بـ `kBulkQuotaExceeded` |
| إلغاء في المنتصف | منفَّذ على Windows CI | إلغاء host لنقل جارٍ؛ توقع `kBulkCancelled`، تحرير الـ section والـ handles، وعدم تقديم نتيجة جزئية |
| مهلة خمول 30 ثانية | منفَّذ على Windows CI | worker متوقف عن التقدم (seam إيقاف)؛ النقل يُلغى بعد المهلة ويُحرَّر، والـ pump يبقى حيًا (`worker.ping` يرد) |
| نافذة منزلقة فوق 64 MiB | منفَّذ على Windows CI | نقل 500 MB عبر نوافذ 64 MiB؛ hash مطابق، وصحة البيانات عند حدود النوافذ بالضبط |
| مسار عربي | منفَّذ على Windows CI | ملف داخل مجلد باسم عربي عبر wide APIs؛ نقل وقراءة ناجحان |
| descriptor غير صالح | جزئي (seam) | unit tests على التحقق من الـ descriptor؛ الـ handle الحقيقي التالف لا يُصنع في CI |
| الـ pump لا يُحجب | منفَّذ على Windows CI | زمن `worker.ping` أثناء نقل 500 MB تحت حد معلن (مع إعلان خطر flake التوقيت) |
| طريق العودة للواجهة (`WebResourceRequested`) | غير منفَّذ | واجهة GUI لا تعمل في CI؛ فحص يدوي على جهاز المالك، ويُعلن UNCOVERED حتى يتم |

## القسم 9 — ما لا يغطيه هذا التصميم

صراحةً، حتى لا يُفترَض وجودها:

- **لا updater**: لا تنزيل تحديثات ولا توقيع حزم ولا تطبيقها.
- **لا شبكة**: لا نقل عبر الشبكة، لا HTTP، لا sockets خارج الـ
  named pipe القائم.
- **لا graphics**: لا rendering ولا مشاركة أسطح GPU؛ الصور بيانات
  بايتات فقط هنا.
- **لا media**: لا تشغيل صوت/فيديو ولا streaming وسائط؛ النقل
  ملفات وbuffers مكتملة، لا تدفقات حية.
