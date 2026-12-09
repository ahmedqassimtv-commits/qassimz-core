# 05 — صيغ الملفات

## 1. `.prproj` — مشروع Premiere

**الحاوية:** gzip (Magic `1F 8B 08 00`) يحتوي XML نصياً. الجذر:

```xml
<PremiereData Version="3">
  ...
</PremiereData>
```

**النموذج:** ليس شجرة منطقية، بل **جدول كائنات مسطّح** (flattened object graph)
مع مراجع. في عيّنة `Standard Template Project.prproj`:

- 1,065 كائناً في المستوى الأول، من 40 نوعاً مختلفاً.
- 534 اسماً وسمياً (tag) في مشروع واحد، و**633** اسماً عبر 30 مشروعاً.
- أكثر الوسوم تكراراً: `Column*` (12,760)، `Name`، `Param`،
  `VideoComponentParam` (8,548)، `Component`، `Node`.

**نمطا المراجع المتعايشان:**

| النمط | السمات | مثال |
|---|---|---|
| رقمي | `ObjectID` / `ObjectRef` | `<VideoClip ObjectID="43">` ... `<Project ObjectRef="1"/>` |
| GUID | `ObjectUID` / `ObjectURef` | `<Sequence ObjectUID="fe485d67-...">` ... `<MasterClip ObjectURef="2a3e794d-..."/>` |

**معرّفات الأصناف (ClassID) حقيقية ومستقرة** — أمثلة مستخرجة:

| الكائن | ClassID |
|---|---|
| `Sequence` | `6a15d903-8739-11d5-af2d-9b7855ad8974` |
| `VideoClipTrack` | `f68dcd81-8805-11d5-af2d-9bfa89d4ddd4` |
| `MasterClip` | `fb11c33a-b0a9-4465-aa94-b6d5db2628cf` |
| `ClipProjectItem` | `cb4e0ed7-aca1-4171-8525-e3658dec06dd` |
| `BinProjectItem` | `dbfd6653-24da-480e-a35e-ba45e9504e4b` |

> لاحظ النمط الزمني في GUID (`11d5` = أكتوبر 2001، والعقدة `9b7855ad8974`).
> هذا يثبت أن نموذج كائنات المشروع يعود إلى Premiere 6.x وما زال يُستخدم.

**قيم ثنائية:** بعض القيم تُضمَّن base64 مع بصمة:

```xml
<StartKeyframeValue Encoding="base64"
    BinaryHash="8c79e83f-0981-6374-69e4-b0d1000001bc">pAEAAAAAAABEMyIRD...</StartKeyframeValue>
```

تظهر `Encoding`/`BinaryHash` 1,784 مرة في القوالب — أي أن أي أداة تحرير
لمشاريع Premiere يجب أن تتعامل مع blob ثنائي، لا نصوص فقط.

**بنية المعاملات (القلب الفعلي للمشروع):**

```
Component
 ├─ Params
 │   └─ Param
 │        ├─ ParameterID
 │        ├─ ParameterControlType
 │        ├─ Name
 │        ├─ IsTimeVarying
 │        ├─ StartKeyframe / StartKeyframePosition / StartKeyframeValue
 │        ├─ LowerBound / UpperBound
 │        └─ UnitsString
 └─ (VideoComponentParam / AudioComponentParam / PointComponentParam / ArbVideoComponentParam)
```

**أدوات**: `gzip` + أي محلّل XML. لا يوجد تشفير؛ الحماية الوحيدة هي التعقيد
والمراجع المتداخلة. (بالمقابل، `.prproj` الحديث قد يحوي أقساماً مضغوطة إضافية
داخل قيم base64 — وهي ليست مشفّرة، لكنها بصيغة داخلية غير موثّقة.)

## 2. `.epr` — إعدادات التصدير/الاستيراد

XML جذره `PremiereData Version="3"`، ثم:

```
<ExportXMPOptionKey>
<StandardFilters>        ← خيارات عامة (Crop, Deinterlace, FrameBlending...)
<ExporterParam>          ← شجرة خيارات المُصدِّر
   ├─ ParamIdentifier
   ├─ ParamAuxType / ParamAuxValue
   ├─ ParamControlType / ParamConstrainedList...
   ├─ ParamIsSlider / ParamIsHidden / ParamIsPassword / ParamIsMultiLine
   └─ ParamContainerItem (تجميع)
```

حجم العيّنات: 994 ملفاً، متوسط عشرات الآلاف من الوسوم (بعضها 53,647 وسم
`ExporterParam`). هذا هو **مخطط واجهة التصدير** الكامل: أي أداة تريد بناء
إعداد تصدير مخصص يمكنها توليد `.epr` صالح من هذه البنية.

## 3. `.sqpreset` — إعداد تسلسل

XML جذره `PremiereData Version="3"`:

```xml
<SequencePreset ObjectRef="1"/>
<SequencePreset ObjectID="1" ClassID="5e73dd7e-4f86-4917-80eb-08ddb2f4a5f3" Version="9">
  <VideoTimeDisplay>110</VideoTimeDisplay>
  <AudioTimeDisplay>200</AudioTimeDisplay>
  <VideoFieldType>0</VideoFieldType>
  <ImmersiveVideoVRConfiguration>{...json...}</ImmersiveVideoVRConfiguration>
  ...
</SequencePreset>
```

ملاحظات: 392 ملفاً؛ `ClassID` واحد لكل الإعدادات (نسخة 9)؛ حقول JSON مضمّنة
لـ VR/Immersive؛ أسماء/أوصاف مترجمة عبر `Names`/`Descriptions`/`NameItem`.

## 4. `.mogrt` — قالب Motion Graphics

**ZIP** (Magic `50 4B 03 04`) يحوي:

| العنصر | الوظيفة |
|---|---|
| `definition.json` | بيانات القالب: `capsuleID`, `capsuleName`, `apiVersion` (1.4)، أسماء مترجمة لكل لغة |
| `project.prgraphic` | مشروع الرسم — **ZIP داخلي** (PK) وليس XML مباشراً |
| `project_<locale>.prgraphic` | نسخ مترجمة (ja_JP, ko_KR, ru_RU, zh_CN...) |
| `thumb.mp4` / `thumb.png` + نسخ مترجمة | معاينات |

`definition.json` هو العقد بين Premiere وMotion Graphics Template؛ تعديله
(الاسم/الوسوم/اللغة) ممكن بأدوات ZIP+JSON دون لمس المشروع.

## 5. `.spi1d` — LUT أحادي البعد (OCIO)

```
Version 1
From -0.24913611 1.468      ← نطاق الإدخال
Length 4096                 ← عدد العيّنات
Components 1
{ -3.0553543940e-02 ... }
```

63 ملفاً في `OpenColorIO-Configs/ACES 1.2/luts`. صيغة OpenColorIO القياسية —
يمكن توليدها/قراءتها بأدوات OCIO.

## 6. مخازن التظليل: `PTX/`

```
PTX/
├─ CUDA/   267 ملف .ptx   (نص PTX جاهز لـ JIT)
├─ CL/     271 ملف .clz   (ZIP يحوي OpenCL binary)
└─ HLSL/   268 مجلد .csod
      ├─ 0.bo        ← JSON يصف ربط الموارد (SRV/UAV/CBV)
      ├─ 0.sig       ← ترويسة DXBC + بصمة
      ├─ 0.cso       ← كائن التظليل المُجمَّع
      ├─ 1.bo / 1.sig / 1.cso ...
      ├─ 16_16_1_4096/   ← مجلدات « permutations » (مقاس البلوك/النوع)
      └─ Entrypoints.json (20 بايت)
```

- `0.bo` مثال: `["ByteAddressSRV", ..., "ByteAddressUAV", "CBV"]`.
- العدد الكلي: 836 ‎.cso‎، 830 ‎.bo‎، 830 ‎.sig‎.
- هذه **ذاكرة مؤقتة مُجمَّعة مسبقاً** (shader cache) وليست مصدر HLSL؛ المصدر
  غير مرفق. إعادة التوليد تحتاج أدوات DXC/glslang.

## 7. `.eve` — لغة واجهات DVA

نص تصريحي (DSL) لبناء الحوارات، يُفسَّر عبر `dvaeve.dll` + `dvaevefactory.dll`:

```
layout prepPlaybackDialog
{
    view dva_dialog(name: '$$$/MediaCoreUI/...=Initializing GPU', identifier:'PrepPlayback', spacing: 15)
    {
        column(...)
        {
            dva_static_text(...)
            dva_progress_bar(... key_start_value:0, key_total_value:100)
            dva_button(name: '$$$...=Minimize', identifier:'minimize')
        }
    }
}
```

449 ملفاً. العناصر الأكثر استخداماً: `dva_static_text` (342)، `dva_checkbox`
(290)، `dva_popup` (280)، `dva_dialog` (135). السلاسل تبدأ بـ`$$$` = مفاتيح
توطين تُحلّ من `zstring/`.

## 8. تخطيطات مساحة العمل: `xml/*WORKSPACELAYOUT.xml`

بنية شجرية من نوع `prop.pair` / `prop.list` / `key` / `string` / `array`:

| الوسم | العدد في `EDITINGWORKSPACELAYOUT.xml` |
|---|---:|
| `prop.pair` | 210 |
| `key` | 210 |
| `string` | 144 |
| `prop.list` | 51 |
| `array` | 47 |
| `int` | 43 |

هذه الملفات تحدد اللوحات وأحجامها — قابلة للتعديل يدوياً (وهو ما تفعله أدوات
تخصيص مساحات العمل).

## 9. صيغ تبادل أخرى

| الصيغة | المكوّن | ملاحظة |
|---|---|---|
| AAF | `AAF.prm`, `AAFCOAPI.dll`, `aafext/AAFINTP.dll`, `AAFPGAPI.dll` | استيراد/تصدير AAF |
| OMF | `Pro4OMFdll64.dll`, `exportOMF` | تصدير OMF |
| FCPXML / OTIO / IMF | `FCPXProjectConverter.prm`, `OTIOProjectConverter.prm`, `IMFProjectConverter.prm` | محوّلات مشاريع |
| XMP | `AdobeXMP*.dll` + `Settings/premiere_private_*_definitions.xml` | مخططات XMP خاصة بـPremiere |
| C2PA | `adobe_c2pa.dll`, `contentauthenticity.dll` | بيانات Content Credentials |

## 10. مخططات XMP الخاصة

`Settings/premiere_private_project_definitions.xml` يعرّف فضاء أسماء
`http://ns.adobe.com/premierePrivateProjectMetaData/1.0/` بعشرات الخصائص
(`Column.Intrinsic.MediaTimebase`, `Column.Intrinsic.FilePath`,
`Column.PropertyText.Status`...)، و`premiere_private_file_properties_definitions.xml`
يعرّف `premierePrivateFileProperties/1.0`. هذه هي الطريقة الرسمية لقراءة/كتابة
بيانات وصفية خاصة بالمشروع خارج Premiere.
