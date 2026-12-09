# 11 — مرجع مخطط `.prproj` (مستخرج من 30 مشروعاً)

## 1. الأرقام

| البند | القيمة |
|---|---:|
| المشاريع المفحوصة | 30 (6 لغات × 5 قوالب) |
| العناصر الكلية | 774,920 |
| أسماء وسوم مختلفة | **633** |
| أسماء سمات مختلفة | **9** فقط |
| الجذر | `PremiereData` (النسخة 3) |

## 2. السمات التسع

| السمة | التكرار | المعنى |
|---|---:|---|
| `Version` | 134,799 | نسخة مخطط الكائن |
| `ObjectRef` | 86,614 | مرجع رقمي لكائن آخر |
| `ClassID` | 85,844 | GUID صنف الكائن |
| `ObjectID` | 83,064 | معرّف رقمي للكائن |
| `Index` | 78,514 | ترتيب داخل حاوية |
| `Encoding` | 4,460 | ترميز قيمة ثنائية (`base64`) |
| `BinaryHash` | 4,460 | بصمة GUID للقيمة الثنائية |
| `ObjectURef` | 4,360 | مرجع GUID لكائن آخر |

> الانضباط الشديد (9 سمات فقط) هو ما يجعل هذه الصيغة قابلة للتحليل آلياً رغم
> 633 نوع كائن.

## 3. أكثر الوسوم تكراراً

| الوسم | التكرار | الأب |
|---|---:|---|
| `Column` + `Column.*` (7 وسوم) | 33,055 لكل منها | `Columns` |
| `Name` | 30,456 | `*ComponentParam` |
| `Param` | 30,396 | `Params` |
| `ParameterControlType` | 30,396 | `*ComponentParam` |
| `ParameterID` | 27,186 | `*ComponentParam` |
| `IsTimeVarying` | 27,185 | `*ComponentParam` |
| `StartKeyframe` | 25,296 | `*ComponentParam` |
| `UpperBound` / `LowerBound` | 22,514 / 21,374 | `VideoComponentParam` |
| `VideoComponentParam` | 21,374 | `PremiereData` |
| `EditTextColumn` | 11,419 | `ProjectViewState.List` |
| `StringColumn` | 10,812 | `ProjectViewState.List` |
| `Component` | 8,962 | `Components` / `AudioComponent` / `VideoFilterComponent` |
| `ID` | 8,590 | `Component` / `Track` / `AudioTrack` |
| `TimecodeColumn` | 7,813 | `ProjectViewState.List` |
| `FrameRate` | 7,310 | `AudioComponent` / `AudioComponentChain` / `AudioTrack` |

## 4. المسارات البنيوية الأكثر شيوعاً

```
/PremiereData/VideoFilterComponent/Component/Params/Param          27,186
/PremiereData/VideoComponentParam                                 21,374
/PremiereData/VideoComponentParam/{IsTimeVarying,ParameterControlType,
                                  ParameterID,StartKeyframe,LowerBound,UpperBound}
/PremiereData/Project/Node/Properties/ProjectViewState.List/EditTextColumn   11,419
/PremiereData/Project/Node/Properties/ProjectViewState.List/StringColumn    10,812
/PremiereData/Project/Node/Properties/ProjectViewState.List/TimecodeColumn   7,813
```

## 5. نموذج لوحة المشروع (Project Panel)

واجهة المشروع ليست «بيانات» فقط، بل **حالة عرض محفوظة**:

```
Project
 └─ Node
     └─ Properties
         └─ ProjectViewState.List
             ├─ EditTextColumn   (Name, ID, Type, Class, Width, IsHidden)
             ├─ StringColumn
             └─ TimecodeColumn
```

كل `Column` يحمل سبع سمات فرعية (`Column.Name`, `Column.ID`, `Column.Type`,
`Column.Class`, `Column.Width`, `Column.IsHidden` + `Column` نفسه). هذا يفسّر
لماذا `Column*` هو أكثر مجموعة وسوم في الملف: **33,055 عموداً** في 30 مشروعاً.

## 6. نموذج المعاملات (المؤثرات/الانتقالات)

```
VideoFilterComponent
 ├─ Component
 │   ├─ ID
 │   └─ <اسم المؤثر/الفلتر>
 └─ Params
     └─ Param                       ← 27,186 مرة
          ├─ ParameterID
          ├─ ParameterControlType
          ├─ Name
          ├─ IsTimeVarying
          ├─ StartKeyframe           ← قيمة/موضع أول keyframe
          ├─ LowerBound / UpperBound
          └─ UnitsString
```

القيم الزمنية تُخزَّن كـ`StartKeyframe` + `StartKeyframePosition` (بمقياس
100 نانوثانية تقريباً؛ مثال: `-91445760000000000` = سنة 1607، وهو «صفر» زمني
داخلي).

## 7. أنواع الحاويات والمراجع

| النمط | مثال | الدلالة |
|---|---|---|
| كائن معرّف | `<VideoClip ObjectID="43" ClassID="9308dbef-...">` | كائن داخل الجدول |
| مرجع رقمي | `<Project ObjectRef="1"/>` | إشارة إلى `ObjectID=1` |
| كائن GUID | `<Sequence ObjectUID="fe485d67-...">` | كائن بهوية دائمة |
| مرجع GUID | `<MasterClip ObjectURef="2a3e794d-..."/>` | إشارة إلى `ObjectUID` |
| حاوية | `<Components><Component .../></Components>` | تجميع |

## 8. قيم ثنائية

```
<StartKeyframeValue Encoding="base64"
    BinaryHash="8c79e83f-0981-6374-69e4-b0d1000001bc">pAEAAAAAAABEMyIRD...</StartKeyframeValue>
```

- `Encoding="base64"` يحدد الترميز، و`BinaryHash` يربط القيمة بنسخة الكائن.
- التكرار: 4,460 قيمة ثنائية في القوالب الـ30.
- المحتوى غالباً blob خاص بمعامل (منحنى، مصفوفة، بيانات نص) وليس مشفّراً.

## 9. عيّنات ClassID

أُحصيت 40+ قيمة `ClassID` مختلفة. أمثلة موثّقة من الملفات:

| الكائن | ClassID |
|---|---|
| `Sequence` | `6a15d903-8739-11d5-af2d-9b7855ad8974` |
| `VideoClipTrack` | `f68dcd81-8805-11d5-af2d-9bfa89d4ddd4` |
| `MasterClip` | `fb11c33a-b0a9-4465-aa94-b6d5db2628cf` |
| `ClipProjectItem` | `cb4e0ed7-aca1-4171-8525-e3658dec06dd` |
| `BinProjectItem` | `dbfd6653-24da-480e-a35e-ba45e9504e4b` |
| `SequencePreset` (من sqpreset) | `5e73dd7e-4f86-4917-80eb-08ddb2f4a5f3` |

القائمة الكاملة في `artifacts/prproj_summary.json` (`classid_samples`).

## 10. القائمة الكاملة

- `artifacts/prproj_tags.csv` — 633 وسماً: التكرار، عدد الملفات، الآباء.
- `artifacts/prproj_attrs.csv` — 9 سمات.
- `artifacts/prproj_paths.csv` — 200 مسار بنيوي.
- `artifacts/prproj_summary.json` — الإحصاءات وعيّنات ClassID/ObjectUID.

## 11. نصيحة عملية لبناء ملف صالح

الحد الأدنى المنطقي (مستنتج من البنية، غير مُختبَر بالتشغيل):

1. `PremiereData Version="3"`.
2. كائن `Project` بـ`ObjectID=1` (أو `ObjectRef=1` من عنصر مشروع).
3. `Project/Node/Properties` لحالة العرض (يمكن حذف `ProjectViewState` غالباً).
4. تسلسل واحد على الأقل `Sequence` بـ`ClassID` الصحيح + `TrackGroups` +
   `VideoTrackGroup`/`AudioTrackGroup` + مسارات + `ClipItems`.
5. مراجع `MasterClip`/`VideoClip` مع `ClassID` صحيحة.

الاختبار الفعلي (فتح الملف في Premiere) هو الطريقة الوحيدة لتأكيد الحد الأدنى؛
وهو خارج نطاق التحليل الساكن.
