#include "LocalAcademicStore.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_set>

#include <sqlite3.h>

#include "Win32DpapiSecret.h"
#include "util/PathUtil.h"
#include "util/StringUtils.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace AcademicTranslate {

namespace {

const std::vector<DomainGlossaryPreset> kDomainPresets = {
        {"eeg_bci", "EEG / 脑机接口"},
        {"cs_ai", "计算机 / AI"},
        {"math_phys", "高数 / 物理"},
        {"general", "通用学术"},
        {"off", "关闭术语"},
};

struct TermSpec {
    const char* en;
    const char* zh;
    const char* phonetic;
    const char* pos;
    const char* note;
};

// --- EEG / Brain-Computer Interface domain termbase (45+ core terms) ---
constexpr TermSpec kEegBciTerms[] = {
        {"brain-computer interface", "脑机接口 (BCI)", "", "n.", "以脑信号直接驱动外部设备的交互系统"},
        {"event-related potential", "事件相关电位 (ERP)", "", "n.", "由特定事件锁时诱发的脑电波形"},
        {"steady-state visual evoked potential", "稳态视觉诱发电位 (SSVEP)", "", "n.", "周期性视觉刺激诱发的稳态脑电响应"},
        {"motor imagery", "运动想象 (MI)", "", "n.", "想象肢体运动但不产生实际肌肉收缩"},
        {"power spectral density", "功率谱密度 (PSD)", "", "n.", "信号功率随频率分布的密度"},
        {"independent component analysis", "独立成分分析 (ICA)", "", "n.", "盲源分离方法，常用于去眼电/肌电伪迹"},
        {"common spatial pattern", "共空间模式 (CSP)", "", "n.", "运动想象 EEG 经典空间滤波特征提取"},
        {"signal-to-noise ratio", "信噪比 (SNR)", "", "n.", "有效信号与背景噪声功率之比"},
        {"reference electrode", "参考电极", "", "n.", "EEG 差分测量所对照的基准电位点"},
        {"band-pass filter", "带通滤波器", "", "n.", "仅允许特定频段通过的滤波器"},
        {"notch filter", "陷波滤波器", "", "n.", "常用于抑制 50Hz/60Hz 工频干扰"},
        {"baseline correction", "基线校正", "", "n.", "扣除刺激前平均电位以对齐各试次"},
        {"ocular artifact", "眼电伪迹", "", "n.", "眨眼或眼动混入 EEG 的非脑源干扰"},
        {"muscle artifact", "肌电伪迹", "", "n.", "咬肌或颈部肌肉活动引起的伪迹"},
        {"noise level", "噪声水平", "", "n.", "背景噪声的幅值或功率量级"},
        {"sampling rate", "采样率", "", "n.", "每秒采集的离散数据点数 (Hz)"},
        {"sampling frequency", "采样频率", "", "n.", "同采样率，单位 Hz"},
        {"signal quality", "信号质量", "", "n.", "信号信噪比、伪迹占比与稳定性综合指标"},
        {"electroencephalogram", "脑电图 (EEG)", "", "n.", "头皮表面记录的大脑电活动曲线"},
        {"electroencephalography", "脑电图描记术 (EEG)", "", "n.", "无创采集与分析大脑电生理活动的技术"},
        {"event-related desynchronization", "事件相关去同步 (ERD)", "", "n.", "节律能量在事件发生后的下降现象"},
        {"event-related synchronization", "事件相关同步 (ERS)", "", "n.", "节律能量在事件发生后的上升现象"},
        {"functional connectivity", "功能连接", "", "n.", "脑区之间时间序列的统计相关性"},
        {"classification accuracy", "分类准确率", "", "n.", "正确判别试次占总试次比例"},
        {"cross-validation", "交叉验证", "", "n.", "评估模型泛化性能的分折检验方法"},
        {"leave-one-out", "留一法", "", "n.", "每次留一个样本/被试作测试集的验证"},
        {"time-frequency", "时频", "", "adj.", "联合刻画时间与频率特征的分析方法"},
        {"artifact", "伪迹", "/ˈɑːrtɪfækt/", "n.", "EEG/医学信号中非目标源的干扰成分（非“人工制品”）"},
        {"artifacts", "伪迹", "/ˈɑːrtɪfækts/", "n.", "artifact 的复数"},
        {"epoch", "数据段", "/ˈepək/", "n.", "围绕事件时间窗切分的信号片段（非“时代”）"},
        {"epochs", "数据段", "/ˈepəks/", "n.", "epoch 的复数"},
        {"trial", "试次", "/ˈtraɪəl/", "n.", "实验中的单次任务或刺激回合（非“审判”）"},
        {"trials", "试次", "/ˈtraɪəlz/", "n.", "trial 的复数"},
        {"subject", "被试", "/ˈsʌbdʒɪkt/", "n.", "参与实验的受试者（非“主题”）"},
        {"subjects", "被试", "/ˈsʌbdʒɪkts/", "n.", "subject 的复数"},
        {"channel", "通道 / 导联", "/ˈtʃænəl/", "n.", "信号采集的电极通道（非“渠道”）"},
        {"channels", "通道 / 导联", "/ˈtʃænəlz/", "n.", "channel 的复数"},
        {"reference", "参考 / 参考电极", "/ˈrefərəns/", "n.", "EEG 电位参考点（文献语境下亦作“参考文献”）"},
        {"electrode", "电极", "/ɪˈlektroʊd/", "n.", "采集生物电信号的导电传感器"},
        {"electrodes", "电极", "/ɪˈlektroʊdz/", "n.", "electrode 的复数"},
        {"impedance", "阻抗", "/ɪmˈpiːdəns/", "n.", "电极与头皮间的接触交流阻抗"},
        {"cortex", "皮层", "/ˈkɔːrteks/", "n.", "大脑皮层"},
        {"cortical", "皮层的", "/ˈkɔːrtɪkəl/", "adj.", "与大脑皮层相关的"},
        {"paradigm", "实验范式", "/ˈpærədaɪm/", "n.", "标准化的实验刺激与任务流程"},
        {"latency", "潜伏期", "/ˈleɪtənsi/", "n.", "从刺激开始到诱发电位波峰的时间"},
        {"amplitude", "幅值 / 振幅", "/ˈæmplɪtuːd/", "n.", "波形峰谷电位幅度 (μV / mV)"},
        {"sampled", "采样", "/ˈsæmpəld/", "v.", "对连续信号按固定间隔离散取值"},
        {"noise", "噪声", "/nɔɪz/", "n.", "干扰有效信号的随机或周期成分"},
        {"preprocessing", "预处理", "", "n.", "滤波、重参考、分段、去伪迹等前置步骤"},
        {"rereferencing", "重参考", "", "n.", "将信号切换至平均参考或双耳参考"},
        {"feature", "特征", "/ˈfiːtʃər/", "n.", "用于分类或建模的信号表征量"},
        {"classifier", "分类器", "/ˈklæsɪfaɪər/", "n.", "完成类别判别的机器学习/深度学习模型"},
        {"session", "实验会次 / 阶段", "/ˈseʃən/", "n.", "跨日或同日的一次完整采集流程"},
        {"headset", "脑电帽 / 头戴设备", "", "n.", "佩戴于头皮上的采集装置"},
        {"montage", "导联排布", "", "n.", "电极在头皮上的空间排列方案"},
};

// --- Computer Science / AI domain termbase (35+ core terms) ---
constexpr TermSpec kCsAiTerms[] = {
        {"ablation study", "消融实验", "", "n.", "逐项移除组件以验证贡献的对照实验"},
        {"ground truth", "真实标签 / 基准真值", "", "n.", "监督学习或评测的参考标准答案"},
        {"attention mechanism", "注意力机制", "", "n.", "动态加权聚焦关键特征的神经网络模块"},
        {"loss function", "损失函数", "", "n.", "衡量模型预测与真值差距的目标函数"},
        {"fine-tuning", "微调", "", "n.", "基于预训练权重在下游任务继续训练"},
        {"feature extraction", "特征提取", "", "n.", "从原始数据中映射出判别性向量"},
        {"domain adaptation", "域自适应", "", "n.", "缓解训练集与测试集分布偏移的方法"},
        {"transfer learning", "迁移学习", "", "n.", "将源域知识迁移至目标域任务"},
        {"state-of-the-art", "当前最佳 (SOTA)", "", "adj.", "在指定基准上达到最优的性能"},
        {"benchmark", "基准测试集", "/ˈbentʃmɑːrk/", "n.", "用于公平横向对比的标准任务与数据"},
        {"backbone", "主干网络", "/ˈbækboʊn/", "n.", "提取通用特征的核心网络架构"},
        {"inference", "推理", "/ˈɪnfərəns/", "n.", "模型部署后的前向预测过程"},
        {"latency", "延迟", "/ˈleɪtənsi/", "n.", "单次请求或前向计算的耗时"},
        {"throughput", "吞吐量", "/ˈθruːpʊt/", "n.", "单位时间处理的样本或 token 数"},
        {"quantization", "量化", "", "n.", "将浮点权重压缩至低比特整数"},
        {"generalization", "泛化能力", "", "n.", "模型在未见测试分布上的表现"},
        {"overfitting", "过拟合", "", "n.", "在训练集上表现过好但在测试集退化"},
        {"underfitting", "欠拟合", "", "n.", "模型容量或训练不足导致偏差过大"},
        {"hyperparameter", "超参数", "", "n.", "需人工设定或搜索的训练控制参数"},
        {"representation", "表征", "", "n.", "隐空间中的特征编码向量"},
        {"embedding", "嵌入向量", "", "n.", "将离散符号或数据映射至连续空间"},
        {"gradient", "梯度", "/ˈɡreɪdiənt/", "n.", "目标函数对参数的一阶偏导向量"},
        {"convergence", "收敛", "/kənˈvɜːrdʒəns/", "n.", "训练损失或迭代过程趋于稳定"},
        {"regularization", "正则化", "", "n.", "约束模型复杂度以防过拟合"},
        {"baseline", "基线方法", "/ˈbeɪslaɪn/", "n.", "用于对照性能提升的参考模型"},
        {"pipeline", "流水线 / 流程", "/ˈpaɪplaɪn/", "n.", "串联多个处理步骤的系统链路"},
        {"token", "词元 (token)", "/ˈtoʊkən/", "n.", "分词器切分后的最小文本单元"},
        {"context", "上下文", "/ˈkɒntekst/", "n.", "理解当前词句所依赖的前后文语境"},
        {"prompt", "提示词", "/prɒmpt/", "n.", "引导大模型生成期望输出的指令"},
        {"epoch", "训练轮次", "/ˈepək/", "n.", "完整遍历一次训练集（AI 语境）"},
        {"batch", "批 / 批次", "/bætʃ/", "n.", "单次梯度更新输入的样本集合"},
        {"robustness", "鲁棒性 / 稳健性", "", "n.", "对噪声、扰动或分布变化的抵抗力"},
        {"scalability", "可扩展性", "", "n.", "随数据或算力规模增长的适应能力"},
        {"encoder", "编码器", "", "n.", "将输入映射为潜空间表示的模块"},
        {"decoder", "解码器", "", "n.", "将潜空间表示重建或生成输出的模块"},
};

// --- Math / Physics domain termbase (35+ core terms) ---
constexpr TermSpec kMathPhysTerms[] = {
        {"equivalent infinitesimal", "等价无穷小", "", "n.", "比值极限为 1 的两个无穷小量"},
        {"partial derivative", "偏导数", "", "n.", "多元函数对单个自变量的变化率"},
        {"inflection point", "拐点", "", "n.", "曲线凹凸性发生改变的分界点"},
        {"tangent line", "切线", "", "n.", "曲线在某点处的最佳线性逼近"},
        {"indefinite integral", "不定积分", "", "n.", "函数的全体原函数族"},
        {"definite integral", "定积分", "", "n.", "区间上的黎曼和极限 / 有向面积"},
        {"removable discontinuity", "可去间断点", "", "n.", "左右极限存在且相等但不同于函数值"},
        {"jump discontinuity", "跳跃间断点", "", "n.", "左右极限存在但不相等的间断点"},
        {"essential discontinuity", "无穷/振荡间断点", "", "n.", "至少一侧极限不存在的间断点"},
        {"differential equation", "微分方程", "", "n.", "包含未知函数及其导数的方程"},
        {"eigenvalue", "特征值", "", "n.", "线性变换下仅缩放方向的缩放因子"},
        {"eigenvector", "特征向量", "", "n.", "线性变换下保持方向不变的非零向量"},
        {"derivative", "导数", "/dɪˈrɪvətɪv/", "n.", "函数在某点的瞬时变化率"},
        {"integral", "积分", "/ˈɪntɪɡrəl/", "n.", "微分的逆运算或累加量"},
        {"limit", "极限", "/ˈlɪmɪt/", "n.", "自变量趋近某值时函数的趋向"},
        {"infinitesimal", "无穷小量", "", "n.", "极限为零的量"},
        {"monotonic", "单调的", "", "adj.", "随自变量增大持续不减或不增"},
        {"convex", "凸的", "/ˈkɒnveks/", "adj.", "任意两点连线位于函数图像上方"},
        {"concave", "凹的", "/kɒnˈkeɪv/", "adj.", "任意两点连线位于函数图像下方"},
        {"convergence", "收敛", "", "n.", "序列或级数趋近有限极限"},
        {"divergence", "发散", "", "n.", "序列或级数不趋近有限极限"},
        {"manifold", "流形", "/ˈmænɪfoʊld/", "n.", "局部同胚于欧氏空间的拓扑空间"},
        {"orthogonal", "正交的", "/ɔːrˈθɒɡənəl/", "adj.", "内积为零的垂直关系"},
        {"lemma", "引理", "/ˈlemə/", "n.", "辅助主定理证明的中间命题"},
        {"corollary", "推论", "/ˈkɒrələri/", "n.", "由定理直接导出的结论"},
        {"theorem", "定理", "/ˈθɪərəm/", "n.", "经严格逻辑证明的真命题"},
        {"hypothesis", "假设 / 假说", "/haɪˈpɒθəsɪs/", "n.", "待验证的前提条件"},
        {"variance", "方差", "/ˈveəriəns/", "n.", "随机变量偏离均值的平方期望"},
        {"entropy", "熵", "/ˈentrəpi/", "n.", "信息不确定性或热力学无序度"},
        {"spectrum", "频谱 / 谱", "/ˈspektrəm/", "n.", "信号或算子的频率/特征分布"},
        {"waveform", "波形", "", "n.", "信号随时间变化的形态"},
        {"amplitude", "振幅", "", "n.", "振荡的最大偏离值"},
        {"phase", "相位", "/feɪz/", "n.", "周期波形在时间轴上的角度位置"},
        {"frequency", "频率", "/ˈfriːkwənsi/", "n.", "单位时间内的周期次数 (Hz)"},
        {"approximation", "近似 / 逼近", "", "n.", "用较简单表达式拟合复杂对象"},
};

// --- General high-frequency academic English dictionary with phonetics ---
constexpr TermSpec kGeneralAcademicDict[] = {
        {"signal", "信号；表明", "/ˈsɪɡnəl/", "n./v.", "传递信息的电生理或物理波形"},
        {"analysis", "分析", "/əˈnæləsɪs/", "n.", "对数据或机制的拆解研究"},
        {"method", "方法", "/ˈmeθəd/", "n.", "完成研究任务的步骤与手段"},
        {"methods", "方法（章节）", "/ˈmeθədz/", "n.", "论文中的实验方法部分"},
        {"result", "结果", "/rɪˈzʌlt/", "n.", "实验或推导所得结论"},
        {"results", "结果（章节）", "/rɪˈzʌlts/", "n.", "论文中的实验结果部分"},
        {"depend", "取决于；依赖", "/dɪˈpend/", "v.", "常与 on 搭配：depend on 取决于"},
        {"depends", "取决于（三单）", "/dɪˈpendz/", "v.", "depend on 取决于"},
        {"quality", "质量；品质", "/ˈkwɒləti/", "n.", "优劣程度或信号保真度"},
        {"level", "水平；量级", "/ˈlevəl/", "n.", "指标所处的数值层级"},
        {"used", "被使用；采用", "/juːzd/", "v.", "be used 用于 / 被采用"},
        {"use", "使用；采用", "/juːz/", "v./n.", "运用某方法或参数"},
        {"figure", "图（论文插图）；数值", "/ˈfɪɡər/", "n.", "Figure 2 即“图 2”"},
        {"table", "表（论文表格）", "/ˈteɪbəl/", "n.", "论文中的数据汇总表"},
        {"section", "节 / 章节", "/ˈsekʃən/", "n.", "论文结构中的小节"},
        {"column", "栏；列", "/ˈkɒləm/", "n.", "双栏排版中的一栏或矩阵的列"},
        {"block", "区块；组块", "/blɒk/", "n.", "实验组块或文本段落块"},
        {"sample", "样本；采样", "/ˈsæmpəl/", "n./v.", "统计样本或信号离散采样"},
        {"data", "数据", "/ˈdeɪtə/", "n.", "实验观测记录"},
        {"model", "模型", "/ˈmɒdəl/", "n.", "数学、统计或深度学习模型"},
        {"performance", "性能；表现", "/pərˈfɔːrməns/", "n.", "算法或系统综合指标"},
        {"significant", "显著的", "/sɪɡˈnɪfɪkənt/", "adj.", "统计学上具有显著差异 (p < 0.05)"},
        {"significantly", "显著地", "/sɪɡˈnɪfɪkəntli/", "adv.", "统计学或幅度上明显地"},
        {"demonstrate", "表明；证明", "/ˈdemənstreɪt/", "v.", "用实验或推导说明"},
        {"evaluate", "评估", "/ɪˈvæljueɪt/", "v.", "衡量模型或方案效果"},
        {"propose", "提出", "/prəˈpoʊz/", "v.", "论文中提出新方法/框架"},
        {"proposed", "所提出的", "/prəˈpoʊzd/", "adj.", "the proposed method 本研究提出的方法"},
        {"experiment", "实验", "/ɪkˈsperɪmənt/", "n.", "验证假说的对照测试"},
        {"experimental", "实验的", "/ɪkˌsperɪˈmentəl/", "adj.", "与实验条件/结果相关"},
        {"distribution", "分布", "/ˌdɪstrɪˈbjuːʃən/", "n.", "概率或空间分布"},
        {"parameter", "参数", "/pəˈræmɪtər/", "n.", "决定系统或模型行为的量"},
        {"threshold", "阈值", "/ˈθreʃhoʊld/", "n.", "判定切换的临界值"},
        {"variance", "方差", "/ˈveəriəns/", "n.", "离散程度度量"},
        {"correlation", "相关性", "/ˌkɒrəˈleɪʃən/", "n.", "两变量间的线性关联程度"},
        {"accuracy", "准确率", "/ˈækjərəsi/", "n.", "正确预测的比例"},
        {"error", "误差；错误", "/ˈerər/", "n.", "观测值与真值之差"},
        {"bias", "偏置；偏差", "/ˈbaɪəs/", "n.", "系统性偏移"},
        {"conclusion", "结论", "/kənˈkluːʒən/", "n.", "全文总结与核心发现"},
        {"abstract", "摘要", "/ˈæbstrækt/", "n.", "论文开头的内容梗概"},
        {"introduction", "引言", "/ˌɪntrəˈdʌkʃən/", "n.", "背景、问题与贡献综述"},
        {"discussion", "讨论", "/dɪˈskʌʃən/", "n.", "结果机理解读与局限分析"},
        {"limitation", "局限性", "/ˌlɪmɪˈteɪʃən/", "n.", "研究方法存在的不足"},
        {"appendix", "附录", "/əˈpendɪks/", "n.", "正文后的补充材料"},
        {"compare", "对比；比较", "/kəmˈpeər/", "v.", "与其他基线方法横向对照"},
        {"compared", "相比", "/kəmˈpeərd/", "v.", "compared with 与……相比"},
        {"improve", "提升；改进", "/ɪmˈpruːv/", "v.", "提高指标或优化体验"},
        {"reduce", "降低；减少", "/rɪˈduːs/", "v.", "削减误差、伪迹或耗时"},
        {"achieve", "达到；取得", "/əˈtʃiːv/", "v.", "实现特定性能水平"},
        {"estimate", "估计", "/ˈestɪmeɪt/", "v./n.", "由样本推断未知量"},
        {"framework", "框架", "/ˈfreɪmwɜːrk/", "n.", "系统整体架构方案"},
        {"algorithm", "算法", "/ˈælɡərɪðəm/", "n.", "可执行的计算步骤集合"},
        {"dataset", "数据集", "/ˈdeɪtəset/", "n.", "结构化样本集合"},
        {"training", "训练", "/ˈtreɪnɪŋ/", "n.", "拟合模型参数的过程"},
        {"validation", "验证", "/ˌvælɪˈdeɪʃən/", "n.", "调参与防过拟合评估"},
        {"testing", "测试", "/ˈtestɪŋ/", "n.", "最终未见样本评测"},
        {"feature", "特征", "/ˈfiːtʃər/", "n.", "用于表征或分类的输入变量"},
        {"module", "模块", "/ˈmɒdjuːl/", "n.", "独立功能单元"},
        {"layer", "层", "/ˈleɪər/", "n.", "神经网络或软件层级"},
        {"attention", "注意力", "/əˈtenʃən/", "n.", "信息聚焦权重机制"},
        {"latency", "延迟 / 潜伏期", "/ˈleɪtənsi/", "n.", "响应耗时（神经信号中译“潜伏期”）"},
        {"measure", "测量；度量", "/ˈmeʒər/", "v./n.", "定量采集或评价指标"},
        {"observe", "观察到；观测", "/əbˈzɜːrv/", "v.", "实验现象记录"},
        {"indicate", "表明；指示", "/ˈɪndɪkeɪt/", "v.", "结果暗示某种规律"},
        {"respectively", "分别地", "/rɪˈspektɪvli/", "adv.", "按前述次序一一对应"},
        {"approximately", "大约；近似", "/əˈprɒksɪmətli/", "adv.", "数值接近估计"},
        {"however", "然而", "/haʊˈevər/", "adv.", "转折逻辑连接词"},
        {"therefore", "因此", "/ˈðeərfɔːr/", "adv.", "因果推导连接词"},
        {"furthermore", "此外", "/ˈfɜːrðərmɔːr/", "adv.", "递进补充连接词"},
        {"consistent", "一致的", "/kənˈsɪstənt/", "adj.", "与已有研究或假设相符"},
        {"robust", "稳健的 / 鲁棒的", "/roʊˈbʌst/", "adj.", "抗干扰能力强"},
        {"efficient", "高效的", "/ɪˈfɪʃənt/", "adj.", "计算或资源利用率高"},
        {"effective", "有效的", "/ɪˈfektɪv/", "adj.", "能够达成预期目标"},
        {"left", "左；左侧", "/left/", "adj.", "方位词"},
        {"right", "右；右侧", "/raɪt/", "adj.", "方位词"},
        {"see", "参见；查看", "/siː/", "v.", "论文交叉引用常用词“参见”"},
        {"page", "页", "/peɪdʒ/", "n.", "文档页码"},
        {"on", "在……上 / 关于", "/ɒn/", "prep.", "介词"},
        {"the", "（定冠词）", "/ðə/", "art.", "特指已提及名词"},
        {"of", "……的", "/ɒv/", "prep.", "所属关系介词"},
        {"with", "使用；具有；与", "/wɪð/", "prep.", "伴随或工具介词"},
        {"from", "从；来自", "/frɒm/", "prep.", "来源介词"},
        {"using", "使用 / 采用", "/ˈjuːzɪŋ/", "prep.", "表示所用方法"},
};

std::string toLowerTrim(const std::string& raw) {
    size_t a = 0;
    while (a < raw.size() && std::isspace(static_cast<unsigned char>(raw[a]))) ++a;
    size_t b = raw.size();
    while (b > a && std::isspace(static_cast<unsigned char>(raw[b - 1]))) --b;
    std::string out;
    out.reserve(b - a);
    for (size_t i = a; i < b; ++i) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(raw[i]))));
    }
    return out;
}

bool isWordChar(unsigned char c) { return std::isalnum(c) || c == '-' || c == '\''; }

bool containsWholePhraseCaseInsensitive(const std::string& haystackLower, const std::string& needleLower) {
    if (needleLower.empty() || haystackLower.size() < needleLower.size()) {
        return false;
    }
    size_t pos = 0;
    while ((pos = haystackLower.find(needleLower, pos)) != std::string::npos) {
        const bool leftOk = (pos == 0) || !isWordChar(static_cast<unsigned char>(haystackLower[pos - 1]));
        const size_t end = pos + needleLower.size();
        const bool rightOk = (end >= haystackLower.size()) || !isWordChar(static_cast<unsigned char>(haystackLower[end]));
        if (leftOk && rightOk) {
            return true;
        }
        pos += 1;
    }
    return false;
}

std::vector<std::string> candidateLemmas(const std::string& lowerWord) {
    std::vector<std::string> cands;
    cands.push_back(lowerWord);
    if (lowerWord.size() > 4 && lowerWord.ends_with("ies")) {
        cands.push_back(lowerWord.substr(0, lowerWord.size() - 3) + "y");
    }
    if (lowerWord.size() > 3 && lowerWord.ends_with("es")) {
        cands.push_back(lowerWord.substr(0, lowerWord.size() - 2));
    }
    if (lowerWord.size() > 2 && lowerWord.ends_with("s") && !lowerWord.ends_with("ss")) {
        cands.push_back(lowerWord.substr(0, lowerWord.size() - 1));
    }
    if (lowerWord.size() > 4 && lowerWord.ends_with("ed")) {
        cands.push_back(lowerWord.substr(0, lowerWord.size() - 2));
        cands.push_back(lowerWord.substr(0, lowerWord.size() - 1));
    }
    if (lowerWord.size() > 5 && lowerWord.ends_with("ing")) {
        cands.push_back(lowerWord.substr(0, lowerWord.size() - 3));
        cands.push_back(lowerWord.substr(0, lowerWord.size() - 3) + "e");
    }
    return cands;
}

template <size_t N>
std::optional<DictionaryEntry> findInTable(const TermSpec (&table)[N], const std::string& needle,
                                           bool isDomain) {
    for (const auto& t: table) {
        if (needle == t.en) {
            return DictionaryEntry{t.en, t.phonetic, t.pos, t.zh, t.note, isDomain};
        }
    }
    return std::nullopt;
}

template <size_t N>
void collectMatchesFromTable(const TermSpec (&table)[N], const std::string& textLower,
                             std::vector<std::pair<std::string, std::string>>& out,
                             std::unordered_set<std::string>& seenEn) {
    // Pass 1: multi-word phrases first so e.g. "reference electrode" wins over bare "reference"
    for (const auto& t: table) {
        if (std::strchr(t.en, ' ') == nullptr && std::strchr(t.en, '-') == nullptr) {
            continue;
        }
        if (seenEn.count(t.en)) continue;
        if (containsWholePhraseCaseInsensitive(textLower, t.en)) {
            seenEn.insert(t.en);
            out.emplace_back(t.en, t.zh);
        }
    }
    // Pass 2: single words (skip if already covered inside an accepted multi-word term)
    for (const auto& t: table) {
        if (std::strchr(t.en, ' ') != nullptr || std::strchr(t.en, '-') != nullptr) {
            continue;
        }
        if (seenEn.count(t.en)) continue;
        bool subsumed = false;
        for (const auto& existing: seenEn) {
            if (existing.size() > std::strlen(t.en) && containsWholePhraseCaseInsensitive(existing, t.en)) {
                subsumed = true;
                break;
            }
        }
        if (subsumed) continue;
        if (containsWholePhraseCaseInsensitive(textLower, t.en)) {
            seenEn.insert(t.en);
            out.emplace_back(t.en, t.zh);
        }
    }
}

std::string getInstallRelativePath(const char* relSubPath) {
#ifdef _WIN32
    wchar_t exeBuf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    if (len > 0) {
        fs::path exePath(exeBuf);
        fs::path candidate = exePath.parent_path().parent_path() / relSubPath;
        if (fs::exists(candidate)) {
            const auto u8 = candidate.u8string();
            return std::string(char_cast(u8));
        }
    }
#else
    (void)relSubPath;
#endif
    return {};
}

}  // namespace

const std::vector<DomainGlossaryPreset>& getDomainGlossaryPresets() { return kDomainPresets; }

const char* getDomainGlossaryDisplayName(const std::string& domainId) {
    for (const auto& p: kDomainPresets) {
        if (domainId == p.id) {
            return p.displayName;
        }
    }
    return kDomainPresets.front().displayName;
}

LocalAcademicStore& LocalAcademicStore::instance() {
    static LocalAcademicStore s;
    return s;
}

LocalAcademicStore::~LocalAcademicStore() {
    std::lock_guard<std::mutex> lk(this->mu);
    if (this->db) {
        sqlite3_close(this->db);
        this->db = nullptr;
    }
}

void LocalAcademicStore::ensureInitializedLocked() {
    if (this->initialized) {
        return;
    }
    this->initialized = true;
    loadExternalTsvLocked();

    const fs::path dbPath = Util::getConfigFile("academic_translate_cache.sqlite3");
    const auto u8 = dbPath.u8string();
    const std::string dbPathStr(char_cast(u8));
    if (sqlite3_open_v2(dbPathStr.c_str(), &this->db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) !=
        SQLITE_OK) {
        if (this->db) {
            sqlite3_close(this->db);
            this->db = nullptr;
        }
        return;
    }
    sqlite3_busy_timeout(this->db, 1500);
    const char* kSchemaSql =
            "CREATE TABLE IF NOT EXISTS trans_cache ("
            "  cache_key TEXT PRIMARY KEY,"
            "  source_text TEXT,"
            "  target_lang TEXT,"
            "  provider_tag TEXT,"
            "  domain_tag TEXT,"
            "  result_text TEXT,"
            "  updated_at INTEGER"
            ");"
            "CREATE TABLE IF NOT EXISTS user_glossary ("
            "  domain TEXT NOT NULL,"
            "  term TEXT NOT NULL,"
            "  translation TEXT NOT NULL,"
            "  updated_at INTEGER,"
            "  PRIMARY KEY(domain, term)"
            ");";
    char* err = nullptr;
    sqlite3_exec(this->db, kSchemaSql, nullptr, nullptr, &err);
    if (err) sqlite3_free(err);
}

void LocalAcademicStore::loadExternalTsvLocked() {
    const std::string tsvPath = getInstallRelativePath("share/xournalpp/dict/academic_dict.tsv");
    if (tsvPath.empty()) {
        return;
    }
    std::ifstream ifs(tsvPath);
    if (!ifs.is_open()) {
        return;
    }
    std::string line;
    size_t loaded = 0;
    while (std::getline(ifs, line) && loaded < 120000) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> cols;
        size_t start = 0;
        while (true) {
            const size_t tab = line.find('\t', start);
            if (tab == std::string::npos) {
                cols.push_back(line.substr(start));
                break;
            }
            cols.push_back(line.substr(start, tab - start));
            start = tab + 1;
        }
        if (cols.size() >= 2) {
            DictionaryEntry e;
            e.term = toLowerTrim(cols[0]);
            if (cols.size() >= 4) {
                e.phonetic = cols[1];
                e.pos = cols[2];
                e.meaning = cols[3];
            } else {
                e.meaning = cols[1];
            }
            if (!e.term.empty() && !e.meaning.empty()) {
                this->externalDictEntries.push_back(std::move(e));
                ++loaded;
            }
        }
    }
}

std::string LocalAcademicStore::makeCacheKey(const std::string& cleanedText, const std::string& targetLang,
                                             const std::string& providerId, const std::string& domainId,
                                             bool includeContext, const std::string& sessionGlossarySig) {
    std::ostringstream oss;
    oss << "v1|" << providerId << "|" << targetLang << "|" << domainId << "|" << (includeContext ? "1" : "0") << "|"
        << sessionGlossarySig << "|" << cleanedText;
    return TranslateCrypto::sha256Hex(oss.str());
}

std::optional<std::string> LocalAcademicStore::lookupCache(const std::string& cacheKey, std::string* outProviderTag) {
    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    if (!this->db) {
        return std::nullopt;
    }
    const char* sql = "SELECT result_text, provider_tag FROM trans_cache WHERE cache_key = ?1 LIMIT 1;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(this->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(stmt, 1, cacheKey.c_str(), static_cast<int>(cacheKey.size()), SQLITE_TRANSIENT);
    std::optional<std::string> res;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* txt = sqlite3_column_text(stmt, 0);
        const unsigned char* tag = sqlite3_column_text(stmt, 1);
        if (txt) {
            res = reinterpret_cast<const char*>(txt);
            if (outProviderTag) {
                *outProviderTag = tag ? reinterpret_cast<const char*>(tag) : "";
            }
        }
    }
    sqlite3_finalize(stmt);
    return res;
}

void LocalAcademicStore::putCache(const std::string& cacheKey, const std::string& sourceText,
                                  const std::string& targetLang, const std::string& providerTag,
                                  const std::string& domainTag, const std::string& resultText) {
    if (cacheKey.empty() || resultText.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    if (!this->db) {
        return;
    }
    const char* sql =
            "INSERT OR REPLACE INTO trans_cache "
            "(cache_key, source_text, target_lang, provider_tag, domain_tag, result_text, updated_at) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, strftime('%s','now'));";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(this->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return;
    }
    sqlite3_bind_text(stmt, 1, cacheKey.c_str(), static_cast<int>(cacheKey.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, sourceText.c_str(), static_cast<int>(std::min<size_t>(sourceText.size(), 4000)),
                      SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, targetLang.c_str(), static_cast<int>(targetLang.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, providerTag.c_str(), static_cast<int>(providerTag.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, domainTag.c_str(), static_cast<int>(domainTag.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, resultText.c_str(), static_cast<int>(resultText.size()), SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

void LocalAcademicStore::pinPersistentTerm(const std::string& domain, const std::string& term,
                                           const std::string& translation) {
    const std::string keyTerm = toLowerTrim(term);
    if (keyTerm.empty() || translation.empty()) {
        return;
    }
    const std::string dom = domain.empty() ? "general" : domain;
    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    if (!this->db) {
        return;
    }
    const char* sql =
            "INSERT OR REPLACE INTO user_glossary (domain, term, translation, updated_at) "
            "VALUES (?1, ?2, ?3, strftime('%s','now'));";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(this->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return;
    }
    sqlite3_bind_text(stmt, 1, dom.c_str(), static_cast<int>(dom.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, keyTerm.c_str(), static_cast<int>(keyTerm.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, translation.c_str(), static_cast<int>(translation.size()), SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

std::vector<std::pair<std::string, std::string>> LocalAcademicStore::getPersistentTerms(const std::string& domain) {
    std::vector<std::pair<std::string, std::string>> out;
    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    if (!this->db) {
        return out;
    }
    const char* sql =
            "SELECT term, translation FROM user_glossary WHERE domain = ?1 OR domain = 'general' "
            "ORDER BY updated_at DESC LIMIT 80;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(this->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }
    sqlite3_bind_text(stmt, 1, domain.c_str(), static_cast<int>(domain.size()), SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* t = sqlite3_column_text(stmt, 0);
        const unsigned char* z = sqlite3_column_text(stmt, 1);
        if (t && z) {
            out.emplace_back(reinterpret_cast<const char*>(t), reinterpret_cast<const char*>(z));
        }
    }
    sqlite3_finalize(stmt);
    return out;
}

std::optional<DictionaryEntry> LocalAcademicStore::lookupDictionaryEntry(const std::string& wordOrPhrase,
                                                                           const std::string& domain) {
    const std::string q = toLowerTrim(wordOrPhrase);
    if (q.empty()) {
        return std::nullopt;
    }

    // Check persistent user glossary first
    const auto userTerms = getPersistentTerms(domain);
    for (const auto& [k, v]: userTerms) {
        if (k == q) {
            return DictionaryEntry{k, "", "术语", v, "已固定的个人术语", true};
        }
    }

    const auto cands = candidateLemmas(q);
    for (const auto& cand: cands) {
        if (domain == "eeg_bci") {
            if (auto hit = findInTable(kEegBciTerms, cand, true)) return hit;
        } else if (domain == "cs_ai") {
            if (auto hit = findInTable(kCsAiTerms, cand, true)) return hit;
        } else if (domain == "math_phys") {
            if (auto hit = findInTable(kMathPhysTerms, cand, true)) return hit;
        }
    }

    for (const auto& cand: cands) {
        if (auto hit = findInTable(kGeneralAcademicDict, cand, false)) {
            return hit;
        }
    }

    // Also allow cross-domain lookup if user left it on "general"
    if (domain == "general") {
        for (const auto& cand: cands) {
            if (auto hit = findInTable(kEegBciTerms, cand, true)) return hit;
            if (auto hit = findInTable(kCsAiTerms, cand, true)) return hit;
            if (auto hit = findInTable(kMathPhysTerms, cand, true)) return hit;
        }
    }

    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    for (const auto& cand: cands) {
        for (const auto& e: this->externalDictEntries) {
            if (e.term == cand) {
                return e;
            }
        }
    }
    return std::nullopt;
}

std::vector<std::pair<std::string, std::string>> LocalAcademicStore::matchDomainTermsInText(
        const std::string& text, const std::string& domain,
        const std::vector<std::pair<std::string, std::string>>& sessionGlossary) {
    std::vector<std::pair<std::string, std::string>> out;
    if (domain == "off" && sessionGlossary.empty()) {
        return out;
    }
    const std::string textLower = toLowerTrim(text);
    if (textLower.empty()) {
        return out;
    }

    std::unordered_set<std::string> seenEn;
    // User session glossary has highest priority
    for (const auto& [en, zh]: sessionGlossary) {
        const std::string enLow = toLowerTrim(en);
        if (!enLow.empty() && !seenEn.count(enLow) && containsWholePhraseCaseInsensitive(textLower, enLow)) {
            seenEn.insert(enLow);
            out.emplace_back(en, zh);
        }
    }
    // Persistent SQLite user glossary next
    if (domain != "off") {
        for (const auto& [en, zh]: getPersistentTerms(domain)) {
            if (!seenEn.count(en) && containsWholePhraseCaseInsensitive(textLower, en)) {
                seenEn.insert(en);
                out.emplace_back(en, zh);
            }
        }
    }

    if (domain == "eeg_bci") {
        collectMatchesFromTable(kEegBciTerms, textLower, out, seenEn);
    } else if (domain == "cs_ai") {
        collectMatchesFromTable(kCsAiTerms, textLower, out, seenEn);
    } else if (domain == "math_phys") {
        collectMatchesFromTable(kMathPhysTerms, textLower, out, seenEn);
    } else if (domain == "general") {
        collectMatchesFromTable(kEegBciTerms, textLower, out, seenEn);
        collectMatchesFromTable(kCsAiTerms, textLower, out, seenEn);
        collectMatchesFromTable(kMathPhysTerms, textLower, out, seenEn);
    }
    if (out.size() > 10) {
        out.resize(10);
    }
    return out;
}

std::string LocalAcademicStore::buildOfflineFallbackText(
        const std::string& text, const std::string& domain,
        const std::vector<std::pair<std::string, std::string>>& sessionGlossary) {
    std::ostringstream oss;
    const auto matched = matchDomainTermsInText(text, domain == "off" ? "general" : domain, sessionGlossary);
    if (!matched.empty()) {
        oss << "【命中的专业术语】\n";
        for (const auto& [en, zh]: matched) {
            oss << "• " << en << " → " << zh << "\n";
        }
        oss << "\n";
    }

    // Tokenize words and lookup in local dictionary for dry offline comprehension
    std::vector<std::string> glossLines;
    std::unordered_set<std::string> seen;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && !std::isalpha(static_cast<unsigned char>(text[i]))) ++i;
        size_t s = i;
        while (i < text.size() && (std::isalpha(static_cast<unsigned char>(text[i])) || text[i] == '-')) ++i;
        if (i <= s) break;
        std::string w = toLowerTrim(text.substr(s, i - s));
        if (w.size() <= 2 || seen.count(w)) continue;
        seen.insert(w);
        if (auto entry = lookupDictionaryEntry(w, domain == "off" ? "general" : domain)) {
            glossLines.push_back("• " + w + (entry->phonetic.empty() ? "" : " " + entry->phonetic) + "：" +
                                 entry->meaning);
        }
        if (glossLines.size() >= 12) break;
    }

    if (!glossLines.empty()) {
        oss << "【本地词典词汇参考】\n";
        for (const auto& ln: glossLines) {
            oss << ln << "\n";
        }
    } else if (matched.empty()) {
        oss << "未在本机内置词典中匹配到词条。\n";
    }
    oss << "\n（当前为离线兜底模式，联网后将自动使用免 Key 通道翻译整句。）";
    return oss.str();
}

// --- OfflineWorkerManager skeleton (auto-release after 120s idle) ---
OfflineWorkerManager& OfflineWorkerManager::instance() {
    static OfflineWorkerManager m;
    return m;
}

OfflineWorkerManager::~OfflineWorkerManager() { shutdownNow(); }

std::string OfflineWorkerManager::getWorkerPath() const {
    return getInstallRelativePath("share/xournalpp/models/xopp-mt-worker.exe");
}

bool OfflineWorkerManager::isWorkerAvailable() const { return !getWorkerPath().empty(); }

void OfflineWorkerManager::touchActivity() {
    std::lock_guard<std::mutex> lk(this->mu);
    this->lastUsed = std::chrono::steady_clock::now();
}

void OfflineWorkerManager::releaseIfIdle() {
    std::lock_guard<std::mutex> lk(this->mu);
    if (!this->processHandle) {
        return;
    }
    const auto elapsed =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - this->lastUsed).count();
    if (elapsed >= IDLE_RELEASE_SECONDS) {
#ifdef _WIN32
        TerminateProcess(static_cast<HANDLE>(this->processHandle), 0);
        CloseHandle(static_cast<HANDLE>(this->processHandle));
#endif
        this->processHandle = nullptr;
        this->running.store(false);
    }
}

void OfflineWorkerManager::shutdownNow() {
    std::lock_guard<std::mutex> lk(this->mu);
    if (!this->processHandle) {
        return;
    }
#ifdef _WIN32
    TerminateProcess(static_cast<HANDLE>(this->processHandle), 0);
    CloseHandle(static_cast<HANDLE>(this->processHandle));
#endif
    this->processHandle = nullptr;
    this->running.store(false);
}

}  // namespace AcademicTranslate
