"""Build the final Chinese report from completed, validated measurements only."""
import collections,json,os,sys
from pathlib import Path
from score import errors,aggregate
ROOT=Path(os.environ.get('MN_EVAL_ROOT','F:/ai-evaluation/nemotron-v10'))

def load(p):return json.loads(p.read_text(encoding='utf-8'))
def rows(p):return [json.loads(l) for l in p.read_text(encoding='utf-8').splitlines()]
def percent(v):return f'{v*100:.2f}%'
def main():
    directory=Path(sys.argv[1]);scores=load(directory/'scores.json');science=load(directory/'science-scores.json');pipeline=load(directory/'pipeline-scores.json')
    expected={'ascend':1315,'fleurs-cmn_hans_cn':945,'fleurs-en_us':647,'fleurs-ja_jp':650}
    for dataset,n in expected.items():
        for model in ['baseline','v10']:assert scores[dataset][model]['utterances']==n,(dataset,model)
    assert len(pipeline['paced'])==6 and len(pipeline['meetings'])==3
    p=['# Nemotron v10 实机对比评测','',
       '日期：2026-10-05。原版 Nemotron 3.5 ASR Q8 与社区 en-zh-ja-v10 Q8，使用同一个已部署的原生 C ABI、Vulkan 后端及默认流式配置。生产插件默认模型未更换。','',
       '设备：AMD Radeon RX 9070 XT 16 GB、Ryzen 7 9700X（16 逻辑核）、Windows x64。模型与测试音频在 F:/ai-evaluation/nemotron-v10；评测工具位于 ../../tools/evaluation。纯准确率批次最多 3 个独立进程并行，其时间与资源数据不用于性能结论；每模型重复 100 条 ASCEND 验证与顺序运行文字一致。实时性能轮次全部隔离、顺序执行。','',
       '## 正式测试集识别结果','',
       '错误率越低越好。默认自动语言；所有条目都按流式解码，包括流结束。CER 为字符错误率，WER 为单词错误率，MER 为中文字＋英文词的混合错误率。','',
       '| 测试集 | 条数 | 指标 | 原版 | v10 | v10 − 原版 |',
       '|---|---:|---|---:|---:|---:|']
    for dataset,n in expected.items():
        s=scores[dataset];delta=s['comparison']['delta_v10_minus_baseline']*100
        p.append(f"| {dataset} | {n} | {s['metric']} | {percent(s['baseline']['error_rate'])} | {percent(s['v10']['error_rate'])} | {delta:+.2f} 个百分点 |")
    p+=['','ASCEND 各语言子集（同一次测试，根据官方标签拆分）：','',
        '| 子集 | 条数 | 原版 | v10 | 原版删除率 | v10 删除率 |','|---|---:|---:|---:|---:|---:|']
    for lang,s in scores['ascend']['by_language'].items():
        a,b=s['baseline'],s['v10'];p.append(f"| {lang} | {a['utterances']} | {percent(a['error_rate'])} | {percent(b['error_rate'])} | {percent(a['deletion_rate'])} | {percent(b['deletion_rate'])} |")
    p+=['','整条音频没有文字输出的数量（不等于所有词都被漏掉的唯一衡量方式）：','',
        '| 测试集 | 原版 | v10 |','|---|---:|---:|']
    for dataset in expected:
        s=scores[dataset];p.append(f"| {dataset} | {s['baseline']['empty']} | {s['v10']['empty']} |")
    p+=['','原版与 v10 每条参考文本、识别文本、插入／删除／替换数量及差异见 comparison-*.json。配对 bootstrap 以 ASCEND 会话或 FLEURS 参考句子为组，结果在 scores.json。ASCEND 只有 4 个测试会话，置信区间不可解释为广泛人群保证。','',
        '## 指定语言对照','',
        '每个语言采用官方顺序前 100 条；选择规则不依赖输出，属于诊断子集。','',
        '| 语言 | 原版自动 | 原版指定 | v10 自动 | v10 指定 |','|---|---:|---:|---:|---:|']
    diagnostic={}
    for dataset in ['fleurs-cmn_hans_cn','fleurs-en_us','fleurs-ja_jp']:
        vals=[];diagnostic[dataset]={}
        for model in ['baseline','v10']:
            fixed=rows(directory/f'{model}-{dataset}-fixed-language-100.jsonl');assert len(fixed)==100
            ids={r['id'] for r in fixed};auto=[r for r in rows(directory/f'{model}-{dataset}.jsonl') if r['id'] in ids]
            for mode,rs in [('auto',auto),('fixed',fixed)]:
                for r in rs:r['score']=errors(r['reference'],r['hypothesis'],r['language'])
                result=aggregate(rs);vals.append(percent(result['error_rate']));diagnostic[dataset][model+'-'+mode]=result
        p.append('| '+dataset+' | '+' | '.join(vals)+' |')
    (directory/'language-diagnostic.json').write_text(json.dumps(diagnostic,indent=2),encoding='utf-8')
    p+=['','## 科学及技术关键词子集','',
        '按预先写入 science.py 的关键词从参考稿筛选，没有按照模型输出挑选。术语召回按“每句每术语出现一次”计数，只匹配原术语，不把同义表达自动算正确。这是程序筛选的诊断，未经逐条人工听审。','',
        '| 子集 | 条数 | 分钟 | 原版错误率 | v10 错误率 | 原版术语召回 | v10 术语召回 |','|---|---:|---:|---:|---:|---:|---:|']
    for dataset in ['ascend','fleurs-cmn_hans_cn','fleurs-en_us']:
        s=science[dataset];a,b=s['models']['baseline'],s['models']['v10']
        p.append(f"| {dataset} | {s['utterances']} | {s['duration_s']/60:.2f} | {percent(a['error_rate'])} | {percent(b['error_rate'])} | {percent(a['term_recall'])} | {percent(b['term_recall'])} |")
    p+=['','其中 ASCEND 只有 24 条混说关键词句；这不足以验证高密度多语言科学会议。FLEURS 科学朗读不能替代混说会议。没有伪造人类听审、使用 TTS 充当真人语料，也没有把其他 ASR 输出当作金标准。','']
    technical=load(directory/'technical-scores.json')
    p+=['## AI 技术术语与实际混说专项','',
        '新增 GigaSpeechBench AIT-CH。包含 RLinf、VLA、πRL 等术语的技术讲座／分享，使用发布者的参考稿和实体标注。每个来源按时间顺序等距选择最多 20 条含术语、长 2–30 秒的片段；选择不依赖识别输出。不是完整的官方基准，也没有完成我方逐条人工听审。','',
        '| 模型 | 来源数 | 条数 | 分钟 | MER | 删除率 | 原文术语召回 |','|---|---:|---:|---:|---:|---:|---:|']
    for model in ['baseline','v10']:
        s=technical[model];p.append(f"| {model} | {s['sources']} | {s['utterances']} | {s['duration_s']/60:.2f} | {percent(s['error_rate'])} | {percent(s['deletion_rate'])} | {percent(s['literal_entity_recall'])} |")
    p+=['','术语召回只做 NFKC、大小写和空白统一；不自动接受翻译、音译或同义词。它不是该基准的官方 B-CER。参考稿原始实体、每条结果和缺失实体保留在 technical-*-details.json。来源与音频留在本地评测目录，没有随插件分发。','',
        '中英混说额外对照：同一批 ASCEND mixed 373 条改为显式 zh-CN 提示，检验指定语言是否帮助中文主导的夹杂英语表达。','',
        '| 模型 | 自动语言 MER | 指定 zh-CN MER |','|---|---:|---:|']
    for model in ['baseline','v10']:
        rs=rows(directory/f'{model}-ascend-mixed-zh-prompt.jsonl');assert len(rs)==373
        for r in rs:r['score']=errors(r['reference'],r['hypothesis'],'mixed')
        p.append(f"| {model} | {percent(scores['ascend']['by_language']['mixed'][model]['error_rate'])} | {percent(aggregate(rs)['error_rate'])} |")
    p+=['',
        '## 真实会议窗口','',
        'AISHELL-4 官方 20 场测试会议，每场固定取中段约 90 秒，向外扩展至完整说话轮次；共 32.19 分钟。固定使用阵列第 0 通道，不做波束成形。开启相同的 V3 说话人模型。','',
        '| 模型 | 展平参考 CER | cpCER | 说话人 DER | 漏检说话人秒数 |','|---|---:|---:|---:|---:|']
    for model in ['baseline','v10']:
        s=pipeline['meetings'][model];cp=s['speaker_attributed_cer'];cp_value=percent(cp['cpCER']) if cp['all_available'] else '未完整覆盖'
        p.append(f"| {model} | {percent(s['asr_flattened_CER']['error_rate'])} | {cp_value} | {percent(s['diarization']['DER'])} | {s['diarization']['miss_s']:.2f} |")
    p+=['','展平 CER 将所有人的参考稿按发言起点连接，重叠讲话会受顺序影响。cpCER 按每个说话人分别串接文字后寻找总字符编辑距离最小的身份置换，未知身份作为独立假设组；先验证 token 文字完整覆盖最终转写。这是本次固定窗口的实现，不是全量官方排行榜成绩。DER 使用 10 ms 帧、零容忍边界、包含重叠、每场最优说话人置换。共享同一个 diarization 模型，替换 ASR 权重不等于改善说话人识别。','',
        '## 原生实时性能','',
        '每轮 120 秒，1／2／4 路分别来自不同会议的真实讲话，按 20 ms 块实时送入，开启说话人识别。所有轮次顺序执行。CPU 为整个评测原生进程的 CPU 时间除以墙钟时间及 16 逻辑核，包含记录和采样。','',
        '| 模型 | 路数 | CPU | 工作集峰值 MiB | GPU 专用峰值 MiB | 首字更新延迟 P95 ms | 说话人稳定 P95 ms | 最大队列 ms | 拒收重试 |','|---|---:|---:|---:|---:|---:|---:|---:|---:|']
    for model in ['baseline','v10']:
        for n in [1,2,4]:
            r=pipeline['paced'][f'{model}-{n}']
            p.append(f"| {model} | {n} | {r['cpu_machine_percent']:.2f}% | {r['peak_working_set_bytes']/2**20:.1f} | {r['gpu_dedicated_peak_bytes']/2**20:.1f} | {r['first_token_p95_ms']:.0f} | {r['speaker_stable_p95_ms']:.0f} | {max(x['max_queue_ms'] for x in r['results']):.0f} | {r['backpressure_retries']} |")
    p+=['','延迟是相对模型 token 时间戳的首次出现／说话人稳定时间，含中间假设，不是人工对齐的声学起点延迟。GPU 内存每秒采样，可能漏过瞬时峰值；未测 GPU 利用率。工作集不是提交内存。短片段 Python 测试的 private commit 另见逐条 JSON，不能与原生工作集混为一谈。定稿延迟、标点终止比例及原始 trace 在 pipeline-scores.json，但没有人工句界标注，因此不声称断句准确率。','',
        '## 转换与结果可靠性','',
        '- 初次转换遗漏 preprocessor.fb，其结果已归档到 invalid-missing-mel-filter，完全排除在本文之外。修正后前处理张量逐值相同、分词器元数据一致，张量形状和精度一致；检查见 model-validation.json。没有完成完整 PyTorch 与 Vulkan 逐层数值对齐。',
        '- v10 的权重配置包含 WenetSpeech 训练／验证清单，故未将其作为独立泛化主证据。两模型与其他公开集的训练重叠情况无法完全排除。',
        '- 所有正式短音频未经追加静音。前 20 条 ASCEND 另有 1 秒静音诊断，保留原始结果；其改善不能替代正式全集。',
        '- 保留模型哈希、数据集版本、DLL 哈希、全部转写、评分规则和失败记录，可复跑。科学术语真实会议仍需新的、许可清晰且经人工逐字核对的专项录音。','',
        '来源：[ASCEND](https://huggingface.co/datasets/CAiRE/ASCEND)、[FLEURS](https://huggingface.co/datasets/google/fleurs)、[AISHELL-4](https://www.openslr.org/111/)、[GigaSpeechBench](https://github.com/SpeechColab/GigaSpeechBench)、[v10](https://huggingface.co/smajji/nemotron-3.5-asr-streaming-0.6b-en-zh-ja-v10)。']
    (directory/'REPORT.md').write_text('\n'.join(p)+'\n',encoding='utf-8')
    print(directory/'REPORT.md')

if __name__=='__main__':main()
