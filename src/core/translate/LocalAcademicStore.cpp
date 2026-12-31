#include "LocalAcademicStore.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <unordered_set>

#include <glib.h>
#include <sqlite3.h>

#include "Win32DpapiSecret.h"
#include "util/PathUtil.h"
#include "util/StringUtils.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <limits.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace AcademicTranslate {

namespace {

const std::vector<DomainGlossaryPreset> kDomainPresets = {
        {"all_science", "全学科（物理·医学·AI·EEG）"},
        {"eeg_bci", "EEG / 脑机接口"},
        {"cs_ai", "计算机 / AI"},
        {"math_phys", "高数 / 物理"},
        {"med_bio", "医学 / 生命科学"},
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
        {"eeg", "脑电图 (EEG)", "/ˌiː iː ˈdʒiː/", "abbr.", "Electroencephalogram，头皮记录的大脑电活动信号"},
        {"bci", "脑机接口 (BCI)", "/ˌbiː siː ˈaɪ/", "abbr.", "Brain-Computer Interface，直接连接脑信号与外部设备"},
        {"p300", "P300 电位", "", "abbr.", "刺激后约 300ms 出现的 ERP 正波，常用于拼写器与注意力检测"},
        {"n100", "N100 电位", "", "abbr.", "刺激后约 100ms 出现的早期感觉诱发负波"},
        {"n200", "N200 电位", "", "abbr.", "刺激后约 200ms 出现的视觉/听觉失匹配或冲突相关负波"},
        {"n400", "N400 电位", "", "abbr.", "语义加工违背引发的约 400ms 负波成分"},
        {"mmn", "失匹配负波 (MMN)", "", "abbr.", "Mismatch Negativity，自动变化检测相关脑电成分"},
        {"snr", "信噪比 (SNR)", "/ˌes en ˈɑːr/", "abbr.", "Signal-to-Noise Ratio，信号与噪声功率比"},
        {"erd", "事件相关去同步 (ERD)", "", "abbr.", "Event-Related Desynchronization，频带能量下降"},
        {"ers", "事件相关同步 (ERS)", "", "abbr.", "Event-Related Synchronization，频带能量上升"},
        {"erp", "事件相关电位 (ERP)", "", "abbr.", "Event-Related Potential，事件锁时平均脑电成分"},
        {"ssvep", "稳态视觉诱发电位 (SSVEP)", "", "abbr.", "Steady-State Visual Evoked Potential"},
        {"mi", "运动想象 (MI)", "", "abbr.", "Motor Imagery，BCI 经典内源范式"},
        {"ica", "独立成分分析 (ICA)", "", "abbr.", "Independent Component Analysis，常用去伪迹算法"},
        {"csp", "共空间模式 (CSP)", "", "abbr.", "Common Spatial Pattern，MI 经典空间滤波"},
        {"car", "全脑平均参考 (CAR)", "", "abbr.", "Common Average Reference，EEG 常用重参考方法"},
        {"psd", "功率谱密度 (PSD)", "", "abbr.", "Power Spectral Density"},
        {"fft", "快速傅里叶变换 (FFT)", "", "abbr.", "Fast Fourier Transform"},
        {"stft", "短时傅里叶变换 (STFT)", "", "abbr.", "Short-Time Fourier Transform"},
        {"eog", "眼电图 (EOG)", "", "abbr.", "Electrooculogram，用于记录/去除眨眼眼动伪迹"},
        {"emg", "肌电图 (EMG)", "", "abbr.", "Electromyogram，肌肉电活动"},
        {"ecg", "心电图 (ECG)", "", "abbr.", "Electrocardiogram，心电伪迹来源之一"},
        {"fmri", "功能磁共振成像 (fMRI)", "", "abbr.", "Functional MRI，血氧水平依赖脑成像"},
        {"fnirs", "功能近红外光谱 (fNIRS)", "", "abbr.", "Functional Near-Infrared Spectroscopy"},
        {"meg", "脑磁图 (MEG)", "", "abbr.", "Magnetoencephalography"},
        {"baseline", "基线", "/ˈbeɪslaɪn/", "n.", "刺激前用于校准电平的参考时间段"},
        {"baselines", "基线", "/ˈbeɪslaɪnz/", "n.", "baseline 的复数"},
        {"bandpass", "带通", "", "adj.", "仅保留目标频段（如 8–30 Hz）"},
        {"filter", "滤波器 / 滤波", "/ˈfɪltər/", "n./v.", "抑制不需要的频率成分"},
        {"filtered", "滤波后的", "", "adj.", "已通过滤波器处理的信号"},
        {"filtering", "滤波", "", "n.", "信号频率筛选处理"},
        {"power", "功率 / 能量", "/ˈpaʊər/", "n.", "EEG 某频段信号的幅值平方或谱能量"},
        {"band", "频段 / 频带", "/bænd/", "n.", "如 α/β/γ 频段"},
        {"alpha", "α 频段 (8–13 Hz)", "/ˈælfə/", "n.", "静息闭眼与注意调控相关脑电节律"},
        {"beta", "β 频段 (13–30 Hz)", "/ˈbeɪtə/", "n.", "运动规划与认知负荷相关节律"},
        {"gamma", "γ 频段 (>30 Hz)", "/ˈɡæmə/", "n.", "高频认知整合相关脑电节律"},
        {"theta", "θ 频段 (4–8 Hz)", "/ˈθeɪtə/", "n.", "记忆编码、困倦与前额调控相关节律"},
        {"delta", "δ 频段 (0.5–4 Hz)", "/ˈdeltə/", "n.", "慢波睡眠或低频漂移相关频段"},
        {"rhythm", "节律", "/ˈrɪðəm/", "n.", "周期性脑电振荡模式"},
        {"oscillation", "神经振荡", "", "n.", "神经元群体同步放电形成的波动"},
        {"scalp", "头皮", "/skælp/", "n.", "无创 EEG 电极贴附表面"},
        {"topography", "脑电地形图", "", "n.", "能量或幅值在头皮空间上的分布图"},
        {"sensorimotor", "感觉运动皮层", "", "adj.", "MI 范式核心激活脑区"},
        {"prefrontal", "前额叶", "", "adj.", "执行控制与工作记忆相关脑区"},
        {"stimulus", "刺激", "/ˈstɪmjʊləs/", "n.", "诱发脑电反应的视觉/听觉/触觉事件"},
        {"stimuli", "刺激（复数）", "/ˈstɪmjʊlaɪ/", "n.", "stimulus 的复数"},
        {"onset", "刺激起始时刻", "/ˈɒnset/", "n.", "标记事件触发的 0ms 时间点"},
        {"cue", "提示信号", "/kjuː/", "n.", "任务开始前的视觉或听觉线索"},
        {"feedback", "反馈", "/ˈfiːdbæk/", "n.", "闭环 BCI 中回传给被试的结果指示"},
        {"calibration", "校准", "", "n.", "正式实验前的个性化模型适配阶段"},
        {"decoding", "解码", "", "n.", "从脑信号中反推意图或认知状态"},
        {"downsample", "降采样", "", "v.", "降低信号采样率以减少计算量"},
        {"resample", "重采样", "", "v.", "改变离散信号的采样频率"},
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
        {"llm", "大语言模型 (LLM)", "", "abbr.", "Large Language Model"},
        {"vlm", "视觉语言模型 (VLM)", "", "abbr.", "Vision-Language Model"},
        {"cnn", "卷积神经网络 (CNN)", "", "abbr.", "Convolutional Neural Network"},
        {"rnn", "循环神经网络 (RNN)", "", "abbr.", "Recurrent Neural Network"},
        {"lstm", "长短期记忆网络 (LSTM)", "", "abbr.", "Long Short-Term Memory"},
        {"mlp", "多层感知机 (MLP)", "", "abbr.", "Multilayer Perceptron"},
        {"vit", "视觉 Transformer (ViT)", "", "abbr.", "Vision Transformer"},
        {"gnn", "图神经网络 (GNN)", "", "abbr.", "Graph Neural Network"},
        {"rl", "强化学习 (RL)", "", "abbr.", "Reinforcement Learning"},
        {"sota", "当前最佳 (SOTA)", "", "abbr.", "State of the Art"},
        {"gpu", "图形处理器 (GPU)", "", "abbr.", "Graphics Processing Unit"},
        {"cpu", "中央处理器 (CPU)", "", "abbr.", "Central Processing Unit"},
        {"iou", "交并比 (IoU)", "", "abbr.", "Intersection over Union"},
        {"auc", "曲线下面积 (AUC)", "", "abbr.", "Area Under Curve"},
        {"roc", "受试者工作特征曲线 (ROC)", "", "abbr.", "Receiver Operating Characteristic"},
        {"nlp", "自然语言处理 (NLP)", "", "abbr.", "Natural Language Processing"},
        {"rag", "检索增强生成 (RAG)", "", "abbr.", "Retrieval-Augmented Generation"},
        {"lora", "低秩适配微调 (LoRA)", "", "abbr.", "Low-Rank Adaptation"},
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
        {"ode", "常微分方程 (ODE)", "", "abbr.", "Ordinary Differential Equation"},
        {"pde", "偏微分方程 (PDE)", "", "abbr.", "Partial Differential Equation"},
        {"svd", "奇异值分解 (SVD)", "", "abbr.", "Singular Value Decomposition"},
        {"pca", "主成分分析 (PCA)", "", "abbr.", "Principal Component Analysis"},
        {"mse", "均方误差 (MSE)", "", "abbr.", "Mean Squared Error"},
        {"rmse", "均方根误差 (RMSE)", "", "abbr.", "Root Mean Squared Error"},
        {"pdf", "概率密度函数 (PDF)", "", "abbr.", "Probability Density Function"},
        {"cdf", "累积分布函数 (CDF)", "", "abbr.", "Cumulative Distribution Function"},
        {"mle", "最大似然估计 (MLE)", "", "abbr.", "Maximum Likelihood Estimation"},
        {"hamiltonian", "哈密顿量 / 哈密顿算符", "/ˌhæmɪlˈtoʊniən/", "n.", "经典力学与量子力学中描述系统总能量的算符或函数"},
        {"lagrangian", "拉格朗日量", "/ləˈɡrɑːndʒiən/", "n.", "动能与势能之差 L = T - V"},
        {"quantum", "量子", "/ˈkwɒntəm/", "n./adj.", "物理量不可再分的最小离散单元"},
        {"wavefunction", "波函数", "", "n.", "量子力学中刻画粒子状态概率幅的函数"},
        {"diffraction", "衍射", "/dɪˈfrækʃən/", "n.", "波绕过障碍物或通过狭缝发生偏折干涉"},
        {"superconductivity", "超导性", "", "n.", "低温下电阻消失与完全抗磁性的宏观量子态"},
        {"thermodynamics", "热力学", "", "n.", "研究热、功、熵及能量转化的物理学分支"},
        {"enthalpy", "焓", "/ˈenθælpi/", "n.", "热力学状态函数 H = U + pV"},
        {"magnetic flux", "磁通量", "", "n.", "穿过曲面的磁感应强度通量"},
        {"qed", "量子电动力学 (QED)", "", "abbr.", "Quantum Electrodynamics"},
        {"qcd", "量子色动力学 (QCD)", "", "abbr.", "Quantum Chromodynamics"},
        {"nmr", "核磁共振 (NMR)", "", "abbr.", "Nuclear Magnetic Resonance"},
        {"xrd", "X 射线衍射 (XRD)", "", "abbr.", "X-Ray Diffraction"},
        {"sem", "扫描电子显微镜 (SEM)", "", "abbr.", "Scanning Electron Microscope"},
        {"tem", "透射电子显微镜 (TEM)", "", "abbr.", "Transmission Electron Microscope"},
};

// --- Medicine & Life Sciences domain termbase ---
constexpr TermSpec kMedBioTerms[] = {
        {"apoptosis", "细胞凋亡", "/ˌæpəpˈtoʊsɪs/", "n.", "受基因调控的程序性细胞死亡"},
        {"pathogenesis", "发病机制 / 致病机理", "/ˌpæθoʊˈdʒenəsɪs/", "n.", "疾病发生与发展的生物学过程"},
        {"homeostasis", "稳态 / 内环境稳定", "/ˌhoʊmioʊˈsteɪsɪs/", "n.", "机体维持内部理化环境相对恒定的机制"},
        {"placebo", "安慰剂", "/pləˈsiːboʊ/", "n.", "临床试验中不含活性成分的对照制剂"},
        {"inflammation", "炎症", "/ˌɪnfləˈmeɪʃən/", "n.", "组织对损伤或感染的防御反应"},
        {"carcinoma", "癌", "/ˌkɑːrsɪˈnoʊmə/", "n.", "起源于上皮组织的恶性肿瘤"},
        {"meta-analysis", "荟萃分析 / Meta 分析", "", "n.", "对多项独立研究结果的定量综合评估"},
        {"biomarker", "生物标志物", "", "n.", "可用于诊断、预后或疗效评价的客观指标"},
        {"pharmacokinetics", "药代动力学 (PK)", "", "n.", "药物在体内的吸收、分布、代谢与排泄过程"},
        {"syndrome", "综合征", "/ˈsɪndroʊm/", "n.", "一组同时出现的典型症状和体征"},
        {"prognosis", "预后", "/prɒɡˈnoʊsɪs/", "n.", "对疾病病程和转归的预测判断"},
        {"incidence", "发病率", "/ˈɪnsɪdəns/", "n.", "一定时期内新发病例占风险人群比例"},
        {"prevalence", "患病率", "/ˈprevələns/", "n.", "某时点现存病例占总人口比例"},
        {"sensitivity", "灵敏度 / 敏感性", "/ˌsensəˈtɪvəti/", "n.", "真阳性率 TP / (TP + FN)"},
        {"specificity", "特异度 / 特异性", "/ˌspesɪˈfɪsəti/", "n.", "真阴性率 TN / (TN + FP)"},
        {"mri", "磁共振成像 (MRI)", "", "abbr.", "Magnetic Resonance Imaging"},
        {"ct", "计算机断层扫描 (CT)", "", "abbr.", "Computed Tomography"},
        {"pet", "正电子发射断层成像 (PET)", "", "abbr.", "Positron Emission Tomography"},
        {"icu", "重症监护室 (ICU)", "", "abbr.", "Intensive Care Unit"},
        {"rct", "随机对照试验 (RCT)", "", "abbr.", "Randomized Controlled Trial"},
        {"pcr", "聚合酶链式反应 (PCR)", "", "abbr.", "Polymerase Chain Reaction"},
        {"qpcr", "实时荧光定量 PCR (qPCR)", "", "abbr.", "Quantitative PCR"},
        {"elisa", "酶联免疫吸附测定 (ELISA)", "", "abbr.", "Enzyme-Linked Immunosorbent Assay"},
        {"crispr", "CRISPR 基因编辑系统", "", "abbr.", "Clustered Regularly Interspaced Short Palindromic Repeats"},
        {"cns", "中枢神经系统 (CNS)", "", "abbr.", "Central Nervous System"},
        {"atp", "三磷酸腺苷 (ATP)", "", "abbr.", "Adenosine Triphosphate，细胞直接能源分子"},
        {"mrna", "信使 RNA (mRNA)", "", "abbr.", "Messenger Ribonucleic Acid"},
        {"or", "比值比 (OR)", "", "abbr.", "Odds Ratio，病例对照研究常用效应量"},
        {"ci", "置信区间 (CI)", "", "abbr.", "Confidence Interval，如 95% CI"},
        {"hr", "风险比 (HR)", "", "abbr.", "Hazard Ratio，生存分析核心指标"},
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

std::string normalizePathKey(const std::string& rawPath) {
    std::string out = rawPath;
    for (char& c: out) {
        if (c == '\\') c = '/';
        else c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string stripOuterPunctImpl(const std::string& raw) {
    auto isTrimByte = [](unsigned char c) {
        return std::isspace(c) || c == '.' || c == ',' || c == ';' || c == ':' || c == '!' || c == '?' ||
               c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}' || c == '"' || c == '\'';
    };
    size_t a = 0;
    while (a < raw.size() && isTrimByte(static_cast<unsigned char>(raw[a]))) ++a;
    size_t b = raw.size();
    while (b > a && isTrimByte(static_cast<unsigned char>(raw[b - 1]))) --b;
    std::string s = raw.substr(a, b - a);
    // Strip common UTF-8 curly quotes / CJK punctuation at edges
    const char* u8Edges[] = {"\xe2\x80\x9c", "\xe2\x80\x9d", "\xe2\x80\x98", "\xe2\x80\x99",
                             "\xe3\x80\x82", "\xef\xbc\x8c", "\xef\xbc\x9b", "\xef\xbc\x9a",
                             "\xef\xbc\x88", "\xef\xbc\x89"};
    bool changed = true;
    while (changed && !s.empty()) {
        changed = false;
        for (const char* p: u8Edges) {
            if (s.size() >= 3 && s.compare(0, 3, p) == 0) {
                s.erase(0, 3);
                changed = true;
            }
            if (s.size() >= 3 && s.compare(s.size() - 3, 3, p) == 0) {
                s.erase(s.size() - 3, 3);
                changed = true;
            }
        }
    }
    return s;
}

std::string toLowerTrim(const std::string& raw) {
    const std::string stripped = stripOuterPunctImpl(raw);
    std::string out;
    out.reserve(stripped.size());
    for (unsigned char c: stripped) {
        out.push_back(static_cast<char>(std::tolower(c)));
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
    auto pushUniq = [&](std::string s) {
        if (!s.empty() && std::find(cands.begin(), cands.end(), s) == cands.end()) {
            cands.push_back(std::move(s));
        }
    };
    pushUniq(lowerWord);

    const size_t n = lowerWord.size();
    // Plural / 3rd-person singular forms
    if (n > 4 && lowerWord.ends_with("ies")) {
        pushUniq(lowerWord.substr(0, n - 3) + "y");
    }
    if (n > 4 && lowerWord.ends_with("ves")) {
        pushUniq(lowerWord.substr(0, n - 3) + "f");
        pushUniq(lowerWord.substr(0, n - 3) + "fe");
    }
    // Latin/Greek scientific plurals
    if (n > 5 && lowerWord.ends_with("ices")) {
        pushUniq(lowerWord.substr(0, n - 4) + "ix");
        pushUniq(lowerWord.substr(0, n - 4) + "ex");
    }
    if (n > 6 && lowerWord.ends_with("omena")) {
        pushUniq(lowerWord.substr(0, n - 5) + "omenon");
    }
    if (n > 5 && lowerWord.ends_with("eria")) {
        pushUniq(lowerWord.substr(0, n - 4) + "erion");
    }
    if (n > 4 && lowerWord.ends_with("tra")) {
        pushUniq(lowerWord.substr(0, n - 3) + "trum");
    }
    if (n > 4 && lowerWord.ends_with("ra")) {
        pushUniq(lowerWord.substr(0, n - 2) + "rum");
    }
    if (n > 5 && lowerWord.ends_with("lei")) {
        pushUniq(lowerWord.substr(0, n - 3) + "leus");
    }
    if (n > 4 && lowerWord.ends_with("li")) {
        pushUniq(lowerWord.substr(0, n - 2) + "lus");
    }
    if (n > 3 && lowerWord.ends_with("es")) {
        pushUniq(lowerWord.substr(0, n - 2));
        pushUniq(lowerWord.substr(0, n - 1));
    }
    if (n > 2 && lowerWord.ends_with("s") && !lowerWord.ends_with("ss")) {
        pushUniq(lowerWord.substr(0, n - 1));
    }
    // Past tense / participle
    if (n > 4 && lowerWord.ends_with("ied")) {
        pushUniq(lowerWord.substr(0, n - 3) + "y");
    }
    if (n > 4 && lowerWord.ends_with("ed")) {
        const std::string stem = lowerWord.substr(0, n - 2);
        pushUniq(stem);
        pushUniq(lowerWord.substr(0, n - 1));
        if (stem.size() >= 3 && stem[stem.size() - 1] == stem[stem.size() - 2] &&
            std::isalpha(static_cast<unsigned char>(stem.back()))) {
            pushUniq(stem.substr(0, stem.size() - 1));
        }
    }
    // Progressive / gerund
    if (n > 5 && lowerWord.ends_with("ing")) {
        const std::string stem = lowerWord.substr(0, n - 3);
        pushUniq(stem);
        pushUniq(stem + "e");
        if (stem.size() >= 3 && stem[stem.size() - 1] == stem[stem.size() - 2] &&
            std::isalpha(static_cast<unsigned char>(stem.back()))) {
            pushUniq(stem.substr(0, stem.size() - 1));
        }
    }
    // Adverb -> adjective
    if (n > 5 && lowerWord.ends_with("ily")) {
        pushUniq(lowerWord.substr(0, n - 3) + "y");
    }
    if (n > 5 && lowerWord.ends_with("ly")) {
        pushUniq(lowerWord.substr(0, n - 2));
        pushUniq(lowerWord.substr(0, n - 2) + "e");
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

fs::path findInstallRelativeFile(std::initializer_list<const char*> relCandidates) {
    auto tryBases = [&](const std::vector<fs::path>& bases) -> fs::path {
        std::error_code ec;
        for (const fs::path& base: bases) {
            if (base.empty()) continue;
            for (const char* rel: relCandidates) {
                const fs::path candidate = base / rel;
                if (fs::exists(candidate, ec) && !ec) {
                    return candidate;
                }
                ec.clear();
            }
        }
        return {};
    };
#ifdef _WIN32
    wchar_t exeBuf[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    if (len > 0) {
        const fs::path exeDir = fs::path(exeBuf).parent_path();
        return tryBases({exeDir.parent_path(), exeDir.parent_path().parent_path(), exeDir});
    }
#else
    std::vector<fs::path> bases;
    fs::path exePath;
#ifdef __APPLE__
    uint32_t bufSize = 0;
    _NSGetExecutablePath(nullptr, &bufSize);
    if (bufSize > 0) {
        std::string buf(bufSize, '\0');
        if (_NSGetExecutablePath(buf.data(), &bufSize) == 0) {
            std::error_code ec;
            exePath = fs::canonical(fs::path(buf.c_str()), ec);
            if (ec) exePath = fs::path(buf.c_str());
        }
    }
#else
    char buf[PATH_MAX]{};
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        exePath = fs::path(buf);
    }
#endif
    if (!exePath.empty()) {
        const fs::path exeDir = exePath.parent_path();
        bases.push_back(exeDir.parent_path());
        bases.push_back(exeDir.parent_path().parent_path());
        bases.push_back(exeDir);
#ifdef __APPLE__
        bases.push_back(exeDir.parent_path() / "Resources");
#endif
    }
    if (const char* userData = g_get_user_data_dir(); userData && *userData) {
        bases.emplace_back(userData);
        bases.push_back(fs::path(userData) / "xournalpp");
    }
    if (const gchar* const* sysDirs = g_get_system_data_dirs()) {
        for (size_t i = 0; sysDirs[i] != nullptr; ++i) {
            if (*sysDirs[i]) {
                bases.emplace_back(sysDirs[i]);
                bases.push_back(fs::path(sysDirs[i]) / "xournalpp");
            }
        }
    }
    return tryBases(bases);
#endif
    return {};
}

std::string getInstallRelativePath(const char* relSubPath) {
    const fs::path p = findInstallRelativeFile({relSubPath});
    if (p.empty()) {
        return {};
    }
    const auto u8 = p.u8string();
    return std::string(char_cast(u8));
}

bool isMostlyChineseText(const std::string& utf8) {
    size_t cjk = 0;
    size_t latin = 0;
    const char* p = utf8.c_str();
    const char* end = p + utf8.size();
    while (p < end) {
        const gunichar ch = g_utf8_get_char(p);
        if ((ch >= 0x4E00 && ch <= 0x9FFF) || (ch >= 0x3400 && ch <= 0x4DBF)) {
            ++cjk;
        } else if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
            ++latin;
        }
        const char* next = g_utf8_next_char(p);
        if (!next || next <= p) break;
        p = next;
    }
    return cjk >= 2 && cjk * 2 >= latin;
}

bool isPureCjkString(const std::string& utf8, size_t& outCharLen) {
    outCharLen = 0;
    const char* p = utf8.c_str();
    const char* end = p + utf8.size();
    while (p < end) {
        const gunichar ch = g_utf8_get_char(p);
        if (!((ch >= 0x4E00 && ch <= 0x9FFF) || (ch >= 0x3400 && ch <= 0x4DBF))) {
            return false;
        }
        ++outCharLen;
        const char* next = g_utf8_next_char(p);
        if (!next || next <= p) break;
        p = next;
    }
    return outCharLen > 0;
}

/// Strips `[医]`/`[计]` tags, parenthetical notes, and POS prefixes, returning a concise first gloss.
std::string compactFirstChineseGloss(const std::string& rawMeaning) {
    std::string cleaned;
    cleaned.reserve(rawMeaning.size());
    size_t i = 0;
    while (i < rawMeaning.size()) {
        if (rawMeaning[i] == '[') {
            const size_t close = rawMeaning.find(']', i + 1);
            if (close != std::string::npos) {
                i = close + 1;
                continue;
            }
        }
        if (rawMeaning[i] == '(') {
            const size_t close = rawMeaning.find(')', i + 1);
            if (close != std::string::npos) {
                i = close + 1;
                continue;
            }
        }
        if (rawMeaning.compare(i, 3, "\xef\xbc\x88") == 0) {  // （
            const size_t close = rawMeaning.find("\xef\xbc\x89", i + 3);
            if (close != std::string::npos) {
                i = close + 3;
                continue;
            }
        }
        cleaned.push_back(rawMeaning[i++]);
    }
    // Strip leading POS like "n." / "adj." / "v."
    size_t s = 0;
    while (s < cleaned.size() && std::isspace(static_cast<unsigned char>(cleaned[s]))) ++s;
    const size_t dot = cleaned.find('.', s);
    if (dot != std::string::npos && dot - s <= 5) {
        bool allAlpha = true;
        for (size_t k = s; k < dot; ++k) {
            if (!std::isalpha(static_cast<unsigned char>(cleaned[k])) && cleaned[k] != '/') {
                allAlpha = false;
                break;
            }
        }
        if (allAlpha) s = dot + 1;
    }
    while (s < cleaned.size() && std::isspace(static_cast<unsigned char>(cleaned[s]))) ++s;
    // Cut at first delimiter (, / ; / ， / ； / 、 / /)
    size_t bestEnd = cleaned.size();
    for (const char* sep: {",", ";", "/", "\xef\xbc\x8c", "\xef\xbc\x9b", "\xe3\x80\x81"}) {
        const size_t p = cleaned.find(sep, s);
        if (p != std::string::npos && p < bestEnd) {
            bestEnd = p;
        }
    }
    std::string piece = cleaned.substr(s, bestEnd - s);
    while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\t' || piece.back() == '\r')) piece.pop_back();
    return piece.empty() ? rawMeaning : piece;
}

void indexZhTermsFromMeaning(std::unordered_map<std::string, std::string>& idx,
                             const std::string& rawMeaning,
                             const std::string& enTerm,
                             bool overwrite) {
    if (enTerm.empty() || rawMeaning.empty()) return;
    // Remove [...] and (...) / （...） blocks before splitting
    std::string cleaned;
    cleaned.reserve(rawMeaning.size());
    size_t i = 0;
    while (i < rawMeaning.size()) {
        if (rawMeaning[i] == '[') {
            const size_t c = rawMeaning.find(']', i + 1);
            if (c != std::string::npos) {
                i = c + 1;
                cleaned.push_back(';');
                continue;
            }
        }
        if (rawMeaning[i] == '(') {
            const size_t c = rawMeaning.find(')', i + 1);
            if (c != std::string::npos) {
                i = c + 1;
                continue;
            }
        }
        if (rawMeaning.compare(i, 3, "\xef\xbc\x88") == 0) {
            const size_t c = rawMeaning.find("\xef\xbc\x89", i + 3);
            if (c != std::string::npos) {
                i = c + 3;
                continue;
            }
        }
        // Normalize delimiters to '\n'
        if (rawMeaning[i] == ',' || rawMeaning[i] == ';' || rawMeaning[i] == '/') {
            cleaned.push_back('\n');
            ++i;
            continue;
        }
        if (i + 3 <= rawMeaning.size() &&
            (rawMeaning.compare(i, 3, "\xef\xbc\x8c") == 0 ||  // ，
             rawMeaning.compare(i, 3, "\xef\xbc\x9b") == 0 ||  // ；
             rawMeaning.compare(i, 3, "\xe3\x80\x81") == 0)) {  // 、
            cleaned.push_back('\n');
            i += 3;
            continue;
        }
        cleaned.push_back(rawMeaning[i++]);
    }
    std::istringstream iss(cleaned);
    std::string tok;
    while (std::getline(iss, tok)) {
        size_t a = 0;
        while (a < tok.size() && std::isspace(static_cast<unsigned char>(tok[a]))) ++a;
        size_t b = tok.size();
        while (b > a && std::isspace(static_cast<unsigned char>(tok[b - 1]))) --b;
        tok = tok.substr(a, b - a);
        // Strip trailing 的
        if (tok.size() >= 6 && tok.compare(tok.size() - 3, 3, "\xe7\x9a\x84") == 0) {
            tok.erase(tok.size() - 3);
        }
        size_t charLen = 0;
        if (isPureCjkString(tok, charLen) && charLen >= 2 && charLen <= 10) {
            if (overwrite) {
                idx[tok] = enTerm;
            } else {
                idx.try_emplace(tok, enTerm);
            }
        }
    }
}

const char* lookupEnAcademicPhraseGloss(const std::string& lowerPhrase) {
    static const std::unordered_map<std::string, const char*> kPhrases = {
            {"no significant differences were found", "未发现显著差异"},
            {"no significant difference was found", "未发现显著差异"},
            {"no effect was found", "未发现效应"},
            {"no effects were found", "未发现效应"},
            {"no significant effect was found", "未发现显著效应"},
            {"no significant effects were found", "未发现显著效应"},
            {"between the two groups", "在两组之间"},
            {"was sampled at", "采样于"},
            {"were sampled at", "采样于"},
            {"was found", "被发现"},
            {"were found", "被发现"},
            {"did not", "未"},
            {"do not", "不"},
            {"does not", "不"},
            {"decreased by", "降低了"},
            {"increased by", "增加了"},
            {"reduced by", "降低了"},
            {"improved by", "提升了"},
    };
    if (auto it = kPhrases.find(lowerPhrase); it != kPhrases.end()) {
        return it->second;
    }
    return nullptr;
}

const char* lookupEnFunctionGloss(const std::string& lowerWord) {
    static const std::unordered_map<std::string, const char*> kFunc = {
            {"a", ""},          {"an", ""},         {"the", ""},        {"in", "在"},       {"on", "在"},
            {"of", "的"},       {"for", "用于"},    {"to", "至"},       {"by", "通过"},     {"with", "与"},
            {"without", "不带"}, {"from", "从"},    {"across", "跨"},   {"under", "在…下"}, {"between", "之间"},
            {"into", "进入"},   {"through", "通过"}, {"via", "经由"},   {"as", "作为"},     {"at", "在"},
            {"is", "是"},       {"are", "是"},      {"was", "为"},      {"were", "为"},     {"be", "为"},
            {"been", "已"},     {"did", "已"},      {"do", ""},         {"does", ""},       {"done", "完成"},
            {"can", "能够"},    {"may", "可能"},    {"must", "必须"},   {"will", "将"},
            {"not", "不"},      {"no", "无"},       {"never", "从不"},  {"non", "非"},      {"and", "和"},
            {"or", "或"},       {"but", "但"},      {"while", "而"},    {"whereas", "然而"}, {"which", "其"},
            {"that", "该"},     {"this", "这"},     {"these", "这些"},  {"those", "那些"},  {"enable", "使能"},
            {"enables", "使得"}, {"enabled", "使能"}, {"exhibit", "表现"}, {"exhibits", "表现出"},
            {"limit", "限制"},  {"limits", "限制"}, {"show", "表明"},   {"shows", "表明"},  {"provide", "提供"},
            {"provides", "提供"}, {"require", "需要"}, {"requires", "需要"}, {"reduce", "降低"}, {"reduces", "降低"},
            {"reduced", "降低了"}, {"increase", "增加"}, {"increases", "增加"}, {"increased", "增加了"},
            {"decrease", "降低"}, {"decreases", "降低"}, {"decreased", "降低了"},
            {"allow", "允许"},  {"allows", "允许"}, {"have", "具有"},   {"has", "具有"},    {"had", "具有"},
            {"current", "电流"}, {"accuracy", "准确率"}, {"significant", "显著的"},
            {"difference", "差异"}, {"differences", "差异"}, {"found", "发现"},
            {"proposed", "所提出的"}, {"outperform", "优于"}, {"outperforms", "优于"}, {"outperformed", "优于"},
            {"dose", "剂量"},   {"voltage", "电压"}, {"frequency", "频率"}, {"time", "时间"},
            {"group", "组"},    {"groups", "组"},    {"two", "两"},      {"amplitude", "幅值"},
            {"effect", "效应"},  {"effects", "效应"}, {"value", "数值"},  {"values", "数值"},
            {"result", "结果"},  {"results", "结果"}, {"latency", "潜伏期"}, {"mean", "平均"},
            {"decreased", "降低了"}, {"increased", "增加了"}, {"reduced", "降低了"},
            {"robust", "稳健的"}, {"fault-tolerant", "容错"}, {"superconducting", "超导"},
            {"qubit", "量子比特"}, {"qubits", "量子比特"}, {"coherence", "相干性"},
            {"decoherence", "退相干"}, {"computation", "计算"}, {"topological", "拓扑"},
            {"boundary", "边界"}, {"excitation", "激发"}, {"excitations", "激发"},
            {"condensed", "凝聚"}, {"matter", "物质"}, {"quantum", "量子"}, {"phase", "相"},
            {"phases", "相"}, {"fidelity", "保真度"}, {"gate", "门"}, {"gates", "门"},
    };
    if (auto it = kFunc.find(lowerWord); it != kFunc.end()) {
        return it->second;
    }
    return nullptr;
}

const char* lookupZhConnectorEn(const std::string& zhSlice) {
    static const std::unordered_map<std::string, const char*> kConn = {
            {"中的", "in"},      {"的", "of"},        {"为", "is"},       {"与", "and"},      {"和", "and"},
            {"及", "and"},       {"或", "or"},        {"限制了", "limits"}, {"限制", "limit"},
            {"实现了", "enables"}, {"能够", "can"},   {"用于", "for"},    {"基于", "based on"},
            {"通过", "via"},     {"没有", "without"}, {"不", "not"},      {"非", "non"},
            {"导致", "causes"},  {"影响", "affects"}, {"提高", "improves"}, {"降低", "reduces"},
            {"是", "is"},        {"在", "in"},
            {"脑电信号", "EEG signal"}, {"脑电图", "EEG"}, {"脑电", "EEG"}, {"信号", "signal"},
            {"平均幅值", "mean amplitude"}, {"平均振幅", "mean amplitude"}, {"平均潜伏期", "mean latency"},
            {"平均功率", "mean power"}, {"平均频率", "mean frequency"}, {"平均值", "mean value"},
            {"平均", "mean"}, {"潜伏期", "latency"}, {"振幅", "amplitude"},
            {"采样频率", "sampling frequency"}, {"采样率", "sampling rate"},
            {"幅值", "amplitude"}, {"功率", "power"}, {"频率", "frequency"}, {"伪迹", "artifact"},
            {"被试", "subject"}, {"试次", "trial"}, {"数据段", "epoch"},
            {"量子逻辑门", "quantum logic gate"},
            {"逻辑门", "logic gate"}, {"量子比特", "qubit"}, {"超导量子比特", "superconducting qubit"},
            {"超导", "superconducting"}, {"退相干效应", "decoherence effect"},
            {"退相干", "decoherence"}, {"相干性", "coherence"}, {"保真度", "fidelity"},
            {"拓扑相", "topological phase"}, {"边界激发", "boundary excitation"},
            {"凝聚态", "condensed matter"}, {"效应", "effect"}, {"量子", "quantum"},
            {"误差缓解", "error mitigation"}, {"表面码", "surface code"}, {"纠缠熵", "entanglement entropy"},
    };
    if (auto it = kConn.find(zhSlice); it != kConn.end()) {
        return it->second;
    }
    return nullptr;
}

bool isScientificUnitBase(std::string_view u) {
    static const std::unordered_set<std::string_view> kUnits = {
            "Hz",  "kHz", "MHz", "GHz", "THz", "V",   "mV",  "uV",  "μV",  "µV",  "kV",
            "A",   "mA",  "uA",  "μA",  "µA",  "W",   "mW",  "kW",  "J",   "kJ",
            "eV",  "keV", "MeV", "GeV", "Ω",   "kΩ",  "MΩ",
            "s",   "ms",  "us",  "μs",  "µs",  "ns",  "ps",  "min", "h",
            "g",   "mg",  "kg",  "ug",  "μg",  "µg",  "ng",
            "m",   "cm",  "mm",  "um",  "μm",  "µm",  "nm",  "km",
            "L",   "mL",  "uL",  "μL",  "µL",
            "mol", "mmol", "umol", "μmol", "µmol",
            "M",   "mM",  "uM",  "μM",  "µM",  "nM",
            "Pa",  "kPa", "MPa", "GPa", "bar", "mbar", "atm", "mmHg",
            "dB",  "dBm", "bpm", "rpm", "fps", "bps", "kbps", "Mbps", "Gbps",
            "B",   "KB",  "MB",  "GB",  "TB",  "K",   "°C",  "℃",   "°F",
            "N",   "kN",  "T",   "mT",  "uT",  "μT",  "µT",
            "Gy",  "mGy", "Sv",  "mSv", "Bq",  "cd",  "lm",  "lx",  "rad", "sr",
    };
    return kUnits.find(u) != kUnits.end();
}

bool isScientificUnitToken(std::string_view u) {
    if (isScientificUnitBase(u)) {
        return true;
    }
    const size_t slash = u.find('/');
    if (slash != std::string_view::npos && slash > 0 && slash + 1 < u.size()) {
        return isScientificUnitBase(u.substr(0, slash)) && isScientificUnitBase(u.substr(slash + 1));
    }
    return false;
}

bool isStandaloneProtectedUnit(std::string_view u) {
    if (u.find('/') != std::string_view::npos) {
        return isScientificUnitToken(u);
    }
    return u.size() >= 2 && isScientificUnitBase(u);
}

size_t utf8CharLen(const std::string& s, size_t pos) {
    if (pos >= s.size()) return 0;
    const char* next = g_utf8_next_char(s.c_str() + pos);
    if (!next || next <= s.c_str() + pos) return 1;
    return static_cast<size_t>(next - (s.c_str() + pos));
}

bool isUnitByteChar(const std::string& s, size_t pos, size_t& outLen) {
    unsigned char c = static_cast<unsigned char>(s[pos]);
    if (std::isalpha(c)) {
        outLen = 1;
        return true;
    }
    // UTF-8 μ (CE BC), µ (C2 B5), Ω (CE A9), ° (C2 B0)
    if (pos + 2 <= s.size() &&
        ((s[pos] == '\xCE' && (s[pos + 1] == '\xBC' || s[pos + 1] == '\xA9')) ||
         (s[pos] == '\xC2' && (s[pos + 1] == '\xB5' || s[pos + 1] == '\xB0')))) {
        outLen = 2;
        return true;
    }
    // UTF-8 ℃ (E2 84 83)
    if (pos + 3 <= s.size() && s[pos] == '\xE2' && s[pos + 1] == '\x84' && s[pos + 2] == '\x83') {
        outLen = 3;
        return true;
    }
    outLen = 0;
    return false;
}

/// Scans a numeric literal (optional leading +/-, decimals including leading-dot .001/-.43/+.5,
/// thousands commas, sci notation, %/‰). Rejects bare '.', '+', '-'.
size_t scanNumericLiteral(const std::string& s, size_t pos, bool allowSign) {
    size_t i = pos;
    if (i >= s.size()) return pos;
    if (allowSign && (s[i] == '+' || s[i] == '-')) {
        if (i + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[i + 1]))) {
            ++i;
        } else if (i + 2 < s.size() && s[i + 1] == '.' && std::isdigit(static_cast<unsigned char>(s[i + 2]))) {
            ++i;
        } else {
            return pos;
        }
    }
    if (i >= s.size()) return pos;
    bool hasIntDigits = false;
    bool hasFracDigits = false;
    if (std::isdigit(static_cast<unsigned char>(s[i]))) {
        hasIntDigits = true;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
        // Thousands comma followed by digits
        while (i + 1 < s.size() && s[i] == ',' && std::isdigit(static_cast<unsigned char>(s[i + 1]))) {
            ++i;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
        }
        if (i + 1 < s.size() && s[i] == '.' && std::isdigit(static_cast<unsigned char>(s[i + 1]))) {
            hasFracDigits = true;
            ++i;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
        }
    } else if (s[i] == '.' && i + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[i + 1]))) {
        hasFracDigits = true;
        ++i;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
    } else {
        return pos;
    }
    if (!hasIntDigits && !hasFracDigits) {
        return pos;
    }
    // Scientific notation e.g. 1e-3, 2.5E+4, .5e-2
    if (i + 1 < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        size_t ePos = i + 1;
        if (s[ePos] == '+' || s[ePos] == '-') ++ePos;
        if (ePos < s.size() && std::isdigit(static_cast<unsigned char>(s[ePos]))) {
            i = ePos;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
        }
    }
    if (i < s.size() && s[i] == '%') {
        ++i;
    } else if (i + 3 <= s.size() && s.compare(i, 3, "\xE2\x80\xB0") == 0) {  // ‰
        i += 3;
    }
    return i;
}

/// Scans a case-sensitive SI unit or compound unit (<unit>/<unit>) starting at `pos`.
size_t scanUnitSpan(const std::string& s, size_t pos) {
    size_t i = pos;
    size_t chLen = 0;
    while (i < s.size() && isUnitByteChar(s, i, chLen)) {
        i += chLen;
    }
    if (i == pos) return pos;
    // Allow compound unit like mg/kg, m/s, mmol/L
    if (i < s.size() && s[i] == '/') {
        size_t j = i + 1;
        size_t rLen = 0;
        while (j < s.size() && isUnitByteChar(s, j, rLen)) {
            j += rLen;
        }
        if (j > i + 1) {
            const std::string_view full(s.data() + pos, j - pos);
            if (isScientificUnitToken(full)) {
                return j;
            }
        }
    }
    const std::string_view single(s.data() + pos, i - pos);
    // Ensure we didn't match a unit prefix inside a longer ASCII word (e.g. "min" in "minimum")
    if (i < s.size() && std::isalpha(static_cast<unsigned char>(s[i]))) {
        return pos;
    }
    if (isScientificUnitToken(single)) {
        return i;
    }
    return pos;
}

/// Scans a number optionally followed by a unit (with or without space), returning end byte offset or `pos`.
size_t scanQuantitySpan(const std::string& s, size_t pos, bool allowSign, std::string* outNormalized = nullptr) {
    const size_t numEnd = scanNumericLiteral(s, pos, allowSign);
    if (numEnd == pos) return pos;
    std::string numPart = s.substr(pos, numEnd - pos);

    // Check immediate unit (e.g. "500Hz") or single-space-separated unit (e.g. "500 Hz", "2.5 mg/kg")
    size_t afterSpace = numEnd;
    bool hadSpace = false;
    while (afterSpace < s.size() && (s[afterSpace] == ' ' || s[afterSpace] == '\t')) {
        hadSpace = true;
        ++afterSpace;
    }
    const size_t unitEnd = scanUnitSpan(s, afterSpace);
    if (unitEnd > afterSpace) {
        if (outNormalized) {
            *outNormalized = numPart + (hadSpace ? " " : "") + s.substr(afterSpace, unitEnd - afterSpace);
        }
        return unitEnd;
    }
    if (outNormalized) {
        *outNormalized = std::move(numPart);
    }
    return numEnd;
}

/// Scans statistical/math expressions like `p < 0.01`, `n = 20`, `Δt = 2 ms`.
size_t scanStatExprSpan(const std::string& s, size_t pos) {
    size_t i = pos;
    // Left variable: p, P, n, N, t, F, r, R, z, k, α, Δt
    size_t varEnd = pos;
    if (i < s.size() && (s[i] == 'p' || s[i] == 'P' || s[i] == 'n' || s[i] == 'N' || s[i] == 't' || s[i] == 'F' ||
                         s[i] == 'r' || s[i] == 'R' || s[i] == 'z' || s[i] == 'k')) {
        varEnd = i + 1;
    } else if (i + 2 <= s.size() && s.compare(i, 2, "\xCE\xB1") == 0) {  // α
        varEnd = i + 2;
    } else if (i + 3 <= s.size() && s.compare(i, 3, "\xCE\x94t") == 0) {  // Δt
        varEnd = i + 3;
    } else {
        return pos;
    }
    // Must not be part of a preceding word
    if (pos > 0 && std::isalpha(static_cast<unsigned char>(s[pos - 1]))) {
        return pos;
    }
    if (varEnd < s.size() && std::isalpha(static_cast<unsigned char>(s[varEnd]))) {
        return pos;
    }
    size_t j = varEnd;
    while (j < s.size() && (s[j] == ' ' || s[j] == '\t')) ++j;
    // Comparator operator
    size_t opLen = 0;
    if (j + 2 <= s.size() && (s.compare(j, 2, "<=") == 0 || s.compare(j, 2, ">=") == 0 || s.compare(j, 2, "!=") == 0)) {
        opLen = 2;
    } else if (j < s.size() && (s[j] == '<' || s[j] == '>' || s[j] == '=')) {
        opLen = 1;
    } else if (j + 3 <= s.size() &&
               (s.compare(j, 3, "\xE2\x89\xA4") == 0 ||  // ≤
                s.compare(j, 3, "\xE2\x89\xA5") == 0 ||  // ≥
                s.compare(j, 3, "\xE2\x89\xA0") == 0 ||  // ≠
                s.compare(j, 3, "\xE2\x89\x88") == 0)) { // ≈
        opLen = 3;
    } else if (j + 2 <= s.size() && s.compare(j, 2, "\xC2\xB1") == 0) {  // ±
        opLen = 2;
    } else {
        return pos;
    }
    j += opLen;
    while (j < s.size() && (s[j] == ' ' || s[j] == '\t')) ++j;
    const size_t rhsEnd = scanQuantitySpan(s, j, true);
    if (rhsEnd == j) {
        return pos;
    }
    return rhsEnd;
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
    // Intentionally heap-leaked so overdue detached worker threads never race a destroyed static mutex at exit.
    static LocalAcademicStore* s = new LocalAcademicStore();
    return *s;
}

void LocalAcademicStore::shutdownForExit() {
    std::lock_guard<std::mutex> lk(this->mu);
    this->shuttingDown = true;
    if (this->db) {
        sqlite3_close(this->db);
        this->db = nullptr;
    }
}

LocalAcademicStore::~LocalAcademicStore() { shutdownForExit(); }

void LocalAcademicStore::ensureInitializedLocked() {
    if (this->shuttingDown || this->initialized) {
        return;
    }
    this->initialized = true;

    std::string dbPathStr;
    if (!this->dbPathOverride.empty()) {
        dbPathStr = this->dbPathOverride;
    } else {
        const fs::path dbPath = Util::getConfigFile("academic_translate_cache.sqlite3");
        const auto u8 = dbPath.u8string();
        dbPathStr.assign(char_cast(u8));
    }
    if (sqlite3_open_v2(dbPathStr.c_str(), &this->db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) !=
        SQLITE_OK) {
        if (this->db) {
            sqlite3_close(this->db);
            this->db = nullptr;
        }
        return;
    }
    sqlite3_busy_timeout(this->db, 3000);
    char* walErr = nullptr;
    sqlite3_exec(this->db, "PRAGMA journal_mode=WAL; PRAGMA busy_timeout=3000;", nullptr, nullptr, &walErr);
    if (walErr) sqlite3_free(walErr);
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
            ");"
            "CREATE TABLE IF NOT EXISTS store_meta ("
            "  k TEXT PRIMARY KEY,"
            "  v INTEGER NOT NULL"
            ");"
            "CREATE TABLE IF NOT EXISTS file_workspace_mode ("
            "  norm_path TEXT PRIMARY KEY,"
            "  mode INTEGER NOT NULL,"
            "  updated_at INTEGER"
            ");"
            "CREATE TABLE IF NOT EXISTS ai_chat_threads ("
            "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "  doc_key TEXT NOT NULL,"
            "  doc_name TEXT NOT NULL,"
            "  page_num INTEGER NOT NULL DEFAULT 0,"
            "  title TEXT NOT NULL,"
            "  provider_badge TEXT NOT NULL DEFAULT '',"
            "  preview_snippet TEXT NOT NULL DEFAULT '',"
            "  turn_count INTEGER NOT NULL DEFAULT 0,"
            "  updated_at INTEGER NOT NULL"
            ");"
            "CREATE TABLE IF NOT EXISTS ai_chat_turns ("
            "  thread_id INTEGER NOT NULL,"
            "  seq INTEGER NOT NULL,"
            "  role TEXT NOT NULL,"
            "  body_text TEXT NOT NULL,"
            "  display_text TEXT NOT NULL,"
            "  had_image INTEGER NOT NULL DEFAULT 0,"
            "  PRIMARY KEY (thread_id, seq)"
            ");"
            "CREATE INDEX IF NOT EXISTS idx_ai_threads_doc_time ON ai_chat_threads(doc_key, updated_at DESC);"
            "CREATE INDEX IF NOT EXISTS idx_ai_threads_time ON ai_chat_threads(updated_at DESC);";
    char* err = nullptr;
    sqlite3_exec(this->db, kSchemaSql, nullptr, nullptr, &err);
    if (err) sqlite3_free(err);

    sqlite3_stmt* revStmt = nullptr;
    if (sqlite3_prepare_v2(this->db, "SELECT v FROM store_meta WHERE k = 'glossary_rev' LIMIT 1;", -1, &revStmt,
                           nullptr) == SQLITE_OK) {
        if (sqlite3_step(revStmt) == SQLITE_ROW) {
            this->glossaryRev = static_cast<uint64_t>(std::max<sqlite3_int64>(1, sqlite3_column_int64(revStmt, 0)));
        }
        sqlite3_finalize(revStmt);
    }
}

void LocalAcademicStore::ensureExternalDictLoadedLocked() {
    if (this->externalDictLoaded) {
        return;
    }
    this->externalDictLoaded = true;
    loadExternalTsvLocked();
}

void LocalAcademicStore::ensureReverseZhIndexLocked() {
    if (this->reverseZhIndexBuilt) {
        return;
    }
    ensureExternalDictLoadedLocked();
    this->reverseZhIndexBuilt = true;
    buildReverseZhIndexLocked();
}

void LocalAcademicStore::loadExternalTsvLocked() {
    const fs::path tsvPath = findInstallRelativeFile({
            "share/xournalpp/dict/academic_dict.tsv",
            "share/xournalpp/ui/dict/academic_dict.tsv",
            "ui/dict/academic_dict.tsv",
    });
    if (tsvPath.empty()) {
        return;
    }
    std::ifstream ifs(tsvPath, std::ios::binary);
    if (!ifs.is_open()) {
        return;
    }
    this->externalDictEntries.clear();
    this->externalDictIndex.clear();
    this->externalDictEntries.reserve(80000);
    this->externalDictIndex.reserve(80000);

    std::string line;
    size_t loaded = 0;
    while (std::getline(ifs, line) && loaded < 150000) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') continue;
        std::string_view sv(line);
        std::string_view colViews[4];
        size_t colCount = 0;
        size_t start = 0;
        while (colCount < 4) {
            const size_t tab = sv.find('\t', start);
            if (tab == std::string_view::npos) {
                colViews[colCount++] = sv.substr(start);
                break;
            }
            colViews[colCount++] = sv.substr(start, tab - start);
            start = tab + 1;
        }
        if (colCount >= 2) {
            DictionaryEntry e;
            e.term = toLowerTrim(std::string(colViews[0]));
            if (colCount >= 4) {
                e.phonetic.assign(colViews[1]);
                e.pos.assign(colViews[2]);
                e.meaning.assign(colViews[3]);
            } else {
                e.meaning.assign(colViews[1]);
            }
            if (!e.term.empty() && !e.meaning.empty()) {
                const size_t idx = this->externalDictEntries.size();
                this->externalDictIndex.try_emplace(e.term, idx);
                this->externalDictEntries.push_back(std::move(e));
                ++loaded;
            }
        }
    }
}

void LocalAcademicStore::buildReverseZhIndexLocked() {
    this->zhToEnIndex.clear();
    this->zhToEnIndex.reserve(60000);
    // 1) Scan external 70k science dictionary first (lower priority)
    for (const auto& e: this->externalDictEntries) {
        if (e.term.size() < 2 || e.term.size() > 42) continue;
        indexZhTermsFromMeaning(this->zhToEnIndex, e.meaning, e.term, /*overwrite=*/false);
    }
    // 2) Curated domain & academic tables overwrite generic entries with higher precision
    auto scanTable = [&](auto const& table) {
        for (const auto& t: table) {
            indexZhTermsFromMeaning(this->zhToEnIndex, t.zh, t.en, /*overwrite=*/true);
        }
    };
    scanTable(kGeneralAcademicDict);
    scanTable(kCsAiTerms);
    scanTable(kMedBioTerms);
    scanTable(kEegBciTerms);
    scanTable(kMathPhysTerms);
}

std::optional<DictionaryEntry> LocalAcademicStore::lookupChineseEntry(const std::string& zhWordOrPhrase,
                                                                      const std::string& domain) {
    const std::string key = stripOuterPunctImpl(zhWordOrPhrase);
    if (key.empty()) {
        return std::nullopt;
    }
    // Persistent user glossary reverse match first
    const auto userTerms = getPersistentTerms(domain);
    for (const auto& [en, zh]: userTerms) {
        if (zh == key || zh.find(key) != std::string::npos) {
            return DictionaryEntry{key, "", "术语", en, "已固定的个人术语", true};
        }
    }
    if (const char* hit = lookupZhConnectorEn(key); hit && *hit) {
        return DictionaryEntry{key, "", "术语", hit, "", true};
    }
    std::lock_guard<std::mutex> lk(this->dictMu);
    ensureReverseZhIndexLocked();
    if (auto it = this->zhToEnIndex.find(key); it != this->zhToEnIndex.end()) {
        return DictionaryEntry{key, "", "", it->second, "", false};
    }
    return std::nullopt;
}

std::string LocalAcademicStore::stripOuterPunct(const std::string& raw) { return stripOuterPunctImpl(raw); }

uint64_t LocalAcademicStore::getGlossaryRevision() {
    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    return this->glossaryRev;
}

std::string LocalAcademicStore::makeCacheKey(const std::string& cleanedText, const std::string& targetLang,
                                             const std::string& providerId, const std::string& domainId,
                                             bool includeContext, const std::string& sessionGlossarySig,
                                             const std::string& extraContextSig) {
    const uint64_t rev = LocalAcademicStore::instance().getGlossaryRevision();
    std::ostringstream oss;
    oss << "v2|grev=" << rev << "|" << providerId << "|" << targetLang << "|" << domainId << "|"
        << (includeContext ? "1" : "0") << "|" << sessionGlossarySig;
    if (!extraContextSig.empty()) {
        oss << "|" << extraContextSig;
    }
    oss << "|" << cleanedText;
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

    // Periodically cap trans_cache rows so the SQLite cache never grows unboundedly.
    if ((++this->cachePutCounter % 64U) == 1U) {
        char* pruneErr = nullptr;
        sqlite3_exec(this->db,
                     "DELETE FROM trans_cache WHERE cache_key NOT IN "
                     "(SELECT cache_key FROM trans_cache ORDER BY updated_at DESC LIMIT 2500);",
                     nullptr, nullptr, &pruneErr);
        if (pruneErr) {
            sqlite3_free(pruneErr);
        }
    }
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

    // Bump glossary revision so all prior SQLite translation cache keys invalidate immediately
    ++this->glossaryRev;
    sqlite3_stmt* metaStmt = nullptr;
    if (sqlite3_prepare_v2(this->db, "INSERT OR REPLACE INTO store_meta (k, v) VALUES ('glossary_rev', ?1);", -1,
                           &metaStmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(metaStmt, 1, static_cast<sqlite3_int64>(this->glossaryRev));
        sqlite3_step(metaStmt);
        sqlite3_finalize(metaStmt);
    }
}

std::optional<int> LocalAcademicStore::lookupFileWorkspaceMode(const std::string& rawPath) {
    if (rawPath.empty()) {
        return std::nullopt;
    }
    const std::string key = normalizePathKey(rawPath);
    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    if (!this->db) {
        return std::nullopt;
    }
    const char* sql = "SELECT mode FROM file_workspace_mode WHERE norm_path = ?1 LIMIT 1;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(this->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(stmt, 1, key.c_str(), static_cast<int>(key.size()), SQLITE_TRANSIENT);
    std::optional<int> res;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        res = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return res;
}

void LocalAcademicStore::saveFileWorkspaceMode(const std::string& rawPath, int mode) {
    if (rawPath.empty()) {
        return;
    }
    const std::string key = normalizePathKey(rawPath);
    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    if (!this->db) {
        return;
    }
    const char* sql =
            "INSERT OR REPLACE INTO file_workspace_mode (norm_path, mode, updated_at) "
            "VALUES (?1, ?2, strftime('%s','now'));";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(this->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return;
    }
    sqlite3_bind_text(stmt, 1, key.c_str(), static_cast<int>(key.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, mode);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

namespace {

std::string utf8SafePrefixTruncate(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) {
        return s;
    }
    size_t pos = maxBytes;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0U) == 0x80U) {
        --pos;
    }
    return s.substr(0, pos);
}

bool isBlankText(const std::string& s) {
    for (unsigned char c: s) {
        if (!std::isspace(c)) {
            return false;
        }
    }
    return true;
}

std::string makeAiPreviewSnippet(const std::string& raw, size_t maxBytes) {
    std::string out;
    out.reserve(std::min(raw.size(), maxBytes + 8));
    bool prevSpace = true;
    for (size_t i = 0; i < raw.size() && out.size() < maxBytes + 16; ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
            if (!prevSpace) {
                out.push_back(' ');
                prevSpace = true;
            }
            continue;
        }
        if (c == '|' || c == '#' || c == '*' || c == '`') {
            if (!prevSpace) {
                out.push_back(' ');
                prevSpace = true;
            }
            continue;
        }
        out.push_back(static_cast<char>(c));
        prevSpace = false;
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    if (out.size() > maxBytes) {
        out = utf8SafePrefixTruncate(out, maxBytes) + "…";
    }
    return out;
}

std::string colTextToString(sqlite3_stmt* stmt, int col) {
    const unsigned char* p = sqlite3_column_text(stmt, col);
    if (!p) {
        return {};
    }
    const int n = sqlite3_column_bytes(stmt, col);
    return std::string(reinterpret_cast<const char*>(p), static_cast<size_t>(std::max(0, n)));
}

}  // namespace

void LocalAcademicStore::setDatabasePathForTest(const std::string& dbPath) {
    std::lock_guard<std::mutex> lk(this->mu);
    if (this->db) {
        sqlite3_close(this->db);
        this->db = nullptr;
    }
    this->dbPathOverride = dbPath;
    this->shuttingDown = false;
    this->initialized = false;
}

int64_t LocalAcademicStore::upsertAiThread(int64_t existingId, const std::string& docKey, const std::string& docName,
                                           int pageNum1Based, const std::string& title,
                                           const std::string& providerBadge, const std::vector<AiChatTurn>& turns) {
    // Never archive empty or user-only incomplete threads without an assistant answer.
    std::string lastAssistantText;
    for (auto it = turns.rbegin(); it != turns.rend(); ++it) {
        if (it->role == "assistant" && !isBlankText(it->text)) {
            lastAssistantText = it->text;
            break;
        }
    }
    if (lastAssistantText.empty()) {
        return 0;
    }

    const std::string safeDocKey = docKey.empty() ? "untitled" : docKey;
    const std::string safeDocName = docName.empty() ? "未命名文档" : docName;
    const std::string safeTitle =
            isBlankText(title) ? makeAiPreviewSnippet(lastAssistantText, 54) : utf8SafePrefixTruncate(title, 96);
    const std::string safeBadge = utf8SafePrefixTruncate(providerBadge, 64);
    const std::string preview = makeAiPreviewSnippet(lastAssistantText, 140);
    const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));

    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    if (!this->db) {
        return 0;
    }

    auto execSql = [&](const char* sql) -> bool {
        char* err = nullptr;
        const int rc = sqlite3_exec(this->db, sql, nullptr, nullptr, &err);
        if (err) sqlite3_free(err);
        return rc == SQLITE_OK;
    };

    if (!execSql("BEGIN IMMEDIATE;")) {
        return 0;
    }

    int64_t targetId = 0;
    bool updatedExisting = false;
    if (existingId > 0) {
        sqlite3_stmt* upd = nullptr;
        const char* kUpdSql =
                "UPDATE ai_chat_threads SET doc_key=?1, doc_name=?2, page_num=?3, title=?4, "
                "provider_badge=?5, preview_snippet=?6, turn_count=?7, updated_at=?8 WHERE id=?9;";
        if (sqlite3_prepare_v2(this->db, kUpdSql, -1, &upd, nullptr) != SQLITE_OK) {
            execSql("ROLLBACK;");
            return 0;
        }
        sqlite3_bind_text(upd, 1, safeDocKey.c_str(), static_cast<int>(safeDocKey.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(upd, 2, safeDocName.c_str(), static_cast<int>(safeDocName.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int(upd, 3, std::max(0, pageNum1Based));
        sqlite3_bind_text(upd, 4, safeTitle.c_str(), static_cast<int>(safeTitle.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(upd, 5, safeBadge.c_str(), static_cast<int>(safeBadge.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(upd, 6, preview.c_str(), static_cast<int>(preview.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int64(upd, 7, static_cast<sqlite3_int64>(turns.size()));
        sqlite3_bind_int64(upd, 8, nowSec);
        sqlite3_bind_int64(upd, 9, existingId);
        const int rc = sqlite3_step(upd);
        sqlite3_finalize(upd);
        if (rc != SQLITE_DONE) {
            // Distinguish UPDATE error from missing row: never fall through to INSERT on SQL error.
            execSql("ROLLBACK;");
            return 0;
        }
        if (sqlite3_changes(this->db) > 0) {
            targetId = existingId;
            updatedExisting = true;
        }
    }

    if (!updatedExisting) {
        sqlite3_stmt* ins = nullptr;
        const char* kInsSql =
                "INSERT INTO ai_chat_threads (doc_key, doc_name, page_num, title, provider_badge, "
                "preview_snippet, turn_count, updated_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8);";
        if (sqlite3_prepare_v2(this->db, kInsSql, -1, &ins, nullptr) != SQLITE_OK) {
            execSql("ROLLBACK;");
            return 0;
        }
        sqlite3_bind_text(ins, 1, safeDocKey.c_str(), static_cast<int>(safeDocKey.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, safeDocName.c_str(), static_cast<int>(safeDocName.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int(ins, 3, std::max(0, pageNum1Based));
        sqlite3_bind_text(ins, 4, safeTitle.c_str(), static_cast<int>(safeTitle.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 5, safeBadge.c_str(), static_cast<int>(safeBadge.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 6, preview.c_str(), static_cast<int>(preview.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int64(ins, 7, static_cast<sqlite3_int64>(turns.size()));
        sqlite3_bind_int64(ins, 8, nowSec);
        const int rc = sqlite3_step(ins);
        sqlite3_finalize(ins);
        if (rc != SQLITE_DONE) {
            execSql("ROLLBACK;");
            return 0;
        }
        targetId = sqlite3_last_insert_rowid(this->db);
    }

    // Rewrite turns cleanly for targetId (never persist raw base64 image payloads).
    sqlite3_stmt* delTurns = nullptr;
    if (sqlite3_prepare_v2(this->db, "DELETE FROM ai_chat_turns WHERE thread_id=?1;", -1, &delTurns, nullptr) !=
        SQLITE_OK) {
        execSql("ROLLBACK;");
        return 0;
    }
    sqlite3_bind_int64(delTurns, 1, targetId);
    const int delRc = sqlite3_step(delTurns);
    sqlite3_finalize(delTurns);
    if (delRc != SQLITE_DONE) {
        execSql("ROLLBACK;");
        return 0;
    }

    sqlite3_stmt* insTurn = nullptr;
    const char* kInsTurnSql =
            "INSERT INTO ai_chat_turns (thread_id, seq, role, body_text, display_text, had_image) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6);";
    if (sqlite3_prepare_v2(this->db, kInsTurnSql, -1, &insTurn, nullptr) != SQLITE_OK) {
        execSql("ROLLBACK;");
        return 0;
    }
    for (size_t i = 0; i < turns.size(); ++i) {
        const auto& t = turns[i];
        const std::string body = utf8SafePrefixTruncate(t.text, 65536);
        const std::string disp = utf8SafePrefixTruncate(t.displayText, 1024);
        const int hadImg = (!t.imagePngBase64.empty() || t.hadImageAttachment) ? 1 : 0;
        sqlite3_reset(insTurn);
        sqlite3_clear_bindings(insTurn);
        sqlite3_bind_int64(insTurn, 1, targetId);
        sqlite3_bind_int64(insTurn, 2, static_cast<sqlite3_int64>(i));
        sqlite3_bind_text(insTurn, 3, t.role.c_str(), static_cast<int>(t.role.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(insTurn, 4, body.c_str(), static_cast<int>(body.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(insTurn, 5, disp.c_str(), static_cast<int>(disp.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int(insTurn, 6, hadImg);
        if (sqlite3_step(insTurn) != SQLITE_DONE) {
            sqlite3_finalize(insTurn);
            execSql("ROLLBACK;");
            return 0;
        }
    }
    sqlite3_finalize(insTurn);

    // Enforce hard row cap (120 threads) and prune orphan turns atomically.
    if (!updatedExisting) {
        sqlite3_stmt* prune = nullptr;
        const char* kPruneSql =
                "DELETE FROM ai_chat_threads WHERE id NOT IN ("
                "  SELECT id FROM ai_chat_threads ORDER BY updated_at DESC, id DESC LIMIT ?1"
                ");";
        if (sqlite3_prepare_v2(this->db, kPruneSql, -1, &prune, nullptr) != SQLITE_OK) {
            execSql("ROLLBACK;");
            return 0;
        }
        sqlite3_bind_int64(prune, 1, static_cast<sqlite3_int64>(MAX_SAVED_AI_THREADS));
        const int pruneRc = sqlite3_step(prune);
        sqlite3_finalize(prune);
        if (pruneRc != SQLITE_DONE) {
            execSql("ROLLBACK;");
            return 0;
        }
        if (!execSql("DELETE FROM ai_chat_turns WHERE thread_id NOT IN (SELECT id FROM ai_chat_threads);")) {
            execSql("ROLLBACK;");
            return 0;
        }
    }

    if (!execSql("COMMIT;")) {
        execSql("ROLLBACK;");
        return 0;
    }
    return targetId;
}

std::vector<AiSavedThreadSummary> LocalAcademicStore::listAiThreads(const std::string& docKeyFilter, size_t limit) {
    std::vector<AiSavedThreadSummary> out;
    const size_t safeLimit = std::clamp<size_t>(limit, 1, 200);
    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    if (!this->db) {
        return out;
    }
    sqlite3_stmt* stmt = nullptr;
    const bool filtered = !docKeyFilter.empty();
    const char* sql = filtered
                              ? "SELECT id, doc_key, doc_name, page_num, title, provider_badge, "
                                "preview_snippet, turn_count, updated_at "
                                "FROM ai_chat_threads WHERE doc_key=?1 "
                                "ORDER BY updated_at DESC, id DESC LIMIT ?2;"
                              : "SELECT id, doc_key, doc_name, page_num, title, provider_badge, "
                                "preview_snippet, turn_count, updated_at "
                                "FROM ai_chat_threads "
                                "ORDER BY updated_at DESC, id DESC LIMIT ?1;";
    if (sqlite3_prepare_v2(this->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }
    if (filtered) {
        sqlite3_bind_text(stmt, 1, docKeyFilter.c_str(), static_cast<int>(docKeyFilter.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 2, static_cast<sqlite3_int64>(safeLimit));
    } else {
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(safeLimit));
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        AiSavedThreadSummary s;
        s.id = sqlite3_column_int64(stmt, 0);
        s.docKey = colTextToString(stmt, 1);
        s.docName = colTextToString(stmt, 2);
        s.pageNum1Based = sqlite3_column_int(stmt, 3);
        s.title = colTextToString(stmt, 4);
        s.providerBadge = colTextToString(stmt, 5);
        s.previewSnippet = colTextToString(stmt, 6);
        s.turnCount = static_cast<size_t>(std::max<sqlite3_int64>(0, sqlite3_column_int64(stmt, 7)));
        s.updatedAtEpochSec = sqlite3_column_int64(stmt, 8);
        out.push_back(std::move(s));
    }
    sqlite3_finalize(stmt);
    return out;
}

std::optional<AiSavedThreadRecord> LocalAcademicStore::loadAiThread(int64_t threadId) {
    if (threadId <= 0) {
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    if (!this->db) {
        return std::nullopt;
    }
    AiSavedThreadRecord rec;
    {
        sqlite3_stmt* stmt = nullptr;
        const char* sql =
                "SELECT id, doc_key, doc_name, page_num, title, provider_badge, "
                "preview_snippet, turn_count, updated_at "
                "FROM ai_chat_threads WHERE id=?1 LIMIT 1;";
        if (sqlite3_prepare_v2(this->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            return std::nullopt;
        }
        sqlite3_bind_int64(stmt, 1, threadId);
        if (sqlite3_step(stmt) != SQLITE_ROW) {
            sqlite3_finalize(stmt);
            return std::nullopt;
        }
        rec.meta.id = sqlite3_column_int64(stmt, 0);
        rec.meta.docKey = colTextToString(stmt, 1);
        rec.meta.docName = colTextToString(stmt, 2);
        rec.meta.pageNum1Based = sqlite3_column_int(stmt, 3);
        rec.meta.title = colTextToString(stmt, 4);
        rec.meta.providerBadge = colTextToString(stmt, 5);
        rec.meta.previewSnippet = colTextToString(stmt, 6);
        rec.meta.turnCount = static_cast<size_t>(std::max<sqlite3_int64>(0, sqlite3_column_int64(stmt, 7)));
        rec.meta.updatedAtEpochSec = sqlite3_column_int64(stmt, 8);
        sqlite3_finalize(stmt);
    }
    {
        sqlite3_stmt* stmt = nullptr;
        const char* sql =
                "SELECT role, body_text, display_text, had_image "
                "FROM ai_chat_turns WHERE thread_id=?1 ORDER BY seq ASC;";
        if (sqlite3_prepare_v2(this->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            return std::nullopt;
        }
        sqlite3_bind_int64(stmt, 1, threadId);
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            AiChatTurn t;
            t.role = colTextToString(stmt, 0);
            t.text = colTextToString(stmt, 1);
            t.displayText = colTextToString(stmt, 2);
            t.hadImageAttachment = (sqlite3_column_int(stmt, 3) != 0);
            rec.turns.push_back(std::move(t));
        }
        sqlite3_finalize(stmt);
    }
    return rec;
}

bool LocalAcademicStore::deleteAiThread(int64_t threadId) {
    if (threadId <= 0) {
        return false;
    }
    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    if (!this->db) {
        return false;
    }
    auto execSql = [&](const char* sql) -> bool {
        char* err = nullptr;
        const int rc = sqlite3_exec(this->db, sql, nullptr, nullptr, &err);
        if (err) sqlite3_free(err);
        return rc == SQLITE_OK;
    };
    if (!execSql("BEGIN IMMEDIATE;")) {
        return false;
    }
    sqlite3_stmt* delTurns = nullptr;
    if (sqlite3_prepare_v2(this->db, "DELETE FROM ai_chat_turns WHERE thread_id=?1;", -1, &delTurns, nullptr) !=
        SQLITE_OK) {
        execSql("ROLLBACK;");
        return false;
    }
    sqlite3_bind_int64(delTurns, 1, threadId);
    const int delTurnsRc = sqlite3_step(delTurns);
    sqlite3_finalize(delTurns);
    if (delTurnsRc != SQLITE_DONE) {
        execSql("ROLLBACK;");
        return false;
    }
    int changed = 0;
    sqlite3_stmt* delHdr = nullptr;
    if (sqlite3_prepare_v2(this->db, "DELETE FROM ai_chat_threads WHERE id=?1;", -1, &delHdr, nullptr) != SQLITE_OK) {
        execSql("ROLLBACK;");
        return false;
    }
    sqlite3_bind_int64(delHdr, 1, threadId);
    const int delHdrRc = sqlite3_step(delHdr);
    if (delHdrRc == SQLITE_DONE) {
        changed = sqlite3_changes(this->db);
    }
    sqlite3_finalize(delHdr);
    if (delHdrRc != SQLITE_DONE) {
        execSql("ROLLBACK;");
        return false;
    }
    if (!execSql("COMMIT;")) {
        execSql("ROLLBACK;");
        return false;
    }
    return changed > 0;
}

void LocalAcademicStore::clearAiThreads(const std::string& docKeyFilter) {
    std::lock_guard<std::mutex> lk(this->mu);
    ensureInitializedLocked();
    if (!this->db) {
        return;
    }
    auto execSql = [&](const char* sql) -> bool {
        char* err = nullptr;
        const int rc = sqlite3_exec(this->db, sql, nullptr, nullptr, &err);
        if (err) sqlite3_free(err);
        return rc == SQLITE_OK;
    };
    if (!execSql("BEGIN IMMEDIATE;")) {
        return;
    }
    if (docKeyFilter.empty()) {
        if (!execSql("DELETE FROM ai_chat_turns;") || !execSql("DELETE FROM ai_chat_threads;")) {
            execSql("ROLLBACK;");
            return;
        }
    } else {
        sqlite3_stmt* delTurns = nullptr;
        if (sqlite3_prepare_v2(this->db,
                               "DELETE FROM ai_chat_turns WHERE thread_id IN "
                               "(SELECT id FROM ai_chat_threads WHERE doc_key=?1);",
                               -1, &delTurns, nullptr) != SQLITE_OK) {
            execSql("ROLLBACK;");
            return;
        }
        sqlite3_bind_text(delTurns, 1, docKeyFilter.c_str(), static_cast<int>(docKeyFilter.size()), SQLITE_TRANSIENT);
        const int delTurnsRc = sqlite3_step(delTurns);
        sqlite3_finalize(delTurns);
        if (delTurnsRc != SQLITE_DONE) {
            execSql("ROLLBACK;");
            return;
        }
        sqlite3_stmt* delHdr = nullptr;
        if (sqlite3_prepare_v2(this->db, "DELETE FROM ai_chat_threads WHERE doc_key=?1;", -1, &delHdr, nullptr) !=
            SQLITE_OK) {
            execSql("ROLLBACK;");
            return;
        }
        sqlite3_bind_text(delHdr, 1, docKeyFilter.c_str(), static_cast<int>(docKeyFilter.size()), SQLITE_TRANSIENT);
        const int delHdrRc = sqlite3_step(delHdr);
        sqlite3_finalize(delHdr);
        if (delHdrRc != SQLITE_DONE) {
            execSql("ROLLBACK;");
            return;
        }
    }
    if (!execSql("COMMIT;")) {
        execSql("ROLLBACK;");
    }
}

std::optional<DictionaryEntry> LocalAcademicStore::lookupBuiltinEntryNoExternal(const std::string& wordOrPhrase,
                                                                                 const std::string& domain) {
    const std::string q = toLowerTrim(wordOrPhrase);
    if (q.empty()) {
        return std::nullopt;
    }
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
        } else if (domain == "med_bio") {
            if (auto hit = findInTable(kMedBioTerms, cand, true)) return hit;
        } else if (domain == "all_science" || domain == "general") {
            if (auto hit = findInTable(kMathPhysTerms, cand, true)) return hit;
            if (auto hit = findInTable(kMedBioTerms, cand, true)) return hit;
            if (auto hit = findInTable(kEegBciTerms, cand, true)) return hit;
            if (auto hit = findInTable(kCsAiTerms, cand, true)) return hit;
        }
    }
    for (const auto& cand: cands) {
        if (auto hit = findInTable(kGeneralAcademicDict, cand, false)) {
            return hit;
        }
    }
    for (const auto& cand: cands) {
        if (auto hit = findInTable(kEegBciTerms, cand, true)) return hit;
        if (auto hit = findInTable(kMathPhysTerms, cand, true)) return hit;
        if (auto hit = findInTable(kMedBioTerms, cand, true)) return hit;
        if (auto hit = findInTable(kCsAiTerms, cand, true)) return hit;
    }
    return std::nullopt;
}

std::string LocalAcademicStore::extractCleanTermMeaning(const std::string& wordOrPhrase, const std::string& domain,
                                                        const std::string& fallbackRenderedText) {
    // 1. Prefer contextual meaning parsed straight from the current rendered translation (avoids loading 70k TSV).
    if (!fallbackRenderedText.empty()) {
        std::istringstream iss(fallbackRenderedText);
        std::string line;
        while (std::getline(iss, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            size_t s = 0;
            while (s < line.size() && (line[s] == ' ' || line[s] == '\t')) ++s;
            line = line.substr(s);
            if (line.empty()) continue;
            if (line.front() == '/' && line.back() == '/') continue;
            if (line.rfind("US /", 0) == 0 || line.rfind("UK /", 0) == 0) continue;
            if (line.rfind("说明：", 0) == 0 || line.rfind("（", 0) == 0) continue;
            if (line.rfind("【", 0) == 0) {
                const size_t rb = line.find("】");
                if (rb != std::string::npos) {
                    std::string after = line.substr(rb + 3);  // "】" is 3 UTF-8 bytes
                    while (!after.empty() && after.front() == ' ') after.erase(0, 1);
                    if (!after.empty()) return after;
                }
                continue;
            }
            return line;
        }
    }
    // 2. Fast in-memory persistent glossary + built-in constexpr domain tables.
    if (auto hit = lookupBuiltinEntryNoExternal(wordOrPhrase, domain)) {
        return hit->meaning;
    }
    // 3. Fallback to full external TSV dictionary only when neither AI text nor built-in table had a hit.
    if (auto entry = lookupDictionaryEntry(wordOrPhrase, domain)) {
        return entry->meaning;
    }
    return {};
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
        } else if (domain == "med_bio") {
            if (auto hit = findInTable(kMedBioTerms, cand, true)) return hit;
        } else if (domain == "all_science" || domain == "general") {
            if (auto hit = findInTable(kMathPhysTerms, cand, true)) return hit;
            if (auto hit = findInTable(kMedBioTerms, cand, true)) return hit;
            if (auto hit = findInTable(kEegBciTerms, cand, true)) return hit;
            if (auto hit = findInTable(kCsAiTerms, cand, true)) return hit;
        }
    }

    // Curated academic polysemy overrides before generic ECDICT first-sense glosses
    for (const auto& cand: cands) {
        if (auto hit = findInTable(kGeneralAcademicDict, cand, false)) {
            return hit;
        }
    }

    // O(1) lookup inside 70k multi-disciplinary external science/medical/academic dictionary
    {
        std::lock_guard<std::mutex> lk(this->dictMu);
        ensureExternalDictLoadedLocked();
        for (const auto& cand: cands) {
            if (auto it = this->externalDictIndex.find(cand); it != this->externalDictIndex.end()) {
                return this->externalDictEntries[it->second];
            }
        }
    }

    // Fallback cross-domain check
    for (const auto& cand: cands) {
        if (auto hit = findInTable(kEegBciTerms, cand, true)) return hit;
        if (auto hit = findInTable(kMathPhysTerms, cand, true)) return hit;
        if (auto hit = findInTable(kMedBioTerms, cand, true)) return hit;
        if (auto hit = findInTable(kCsAiTerms, cand, true)) return hit;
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
    } else if (domain == "med_bio") {
        collectMatchesFromTable(kMedBioTerms, textLower, out, seenEn);
    } else if (domain == "all_science" || domain == "general") {
        collectMatchesFromTable(kMathPhysTerms, textLower, out, seenEn);
        collectMatchesFromTable(kMedBioTerms, textLower, out, seenEn);
        collectMatchesFromTable(kEegBciTerms, textLower, out, seenEn);
        collectMatchesFromTable(kCsAiTerms, textLower, out, seenEn);
    }
    if (out.size() > 10) {
        out.resize(10);
    }
    return out;
}

std::string LocalAcademicStore::buildOfflineFallbackText(
        const std::string& text, const std::string& domain,
        const std::vector<std::pair<std::string, std::string>>& sessionGlossary) {
    const std::string effDomain = (domain == "off") ? "general" : domain;
    const std::string trimmed = stripOuterPunctImpl(text);
    if (trimmed.empty()) {
        return "离线翻译仅供参考";
    }

    // --- Branch A: Chinese -> English offline dictionary/phrase translation ---
    if (isMostlyChineseText(text)) {
        size_t pureLen = 0;
        if (isPureCjkString(trimmed, pureLen) && pureLen <= 8) {
            if (auto hit = lookupChineseEntry(trimmed, effDomain)) {
                return hit->meaning + "\n\n离线翻译仅供参考";
            }
        }
        // Build reverse user session map
        std::unordered_map<std::string, std::string> revUser;
        for (const auto& [en, zh]: sessionGlossary) {
            if (!zh.empty() && !en.empty()) revUser[zh] = en;
        }
        for (const auto& [en, zh]: getPersistentTerms(effDomain)) {
            if (!zh.empty() && !en.empty()) revUser.try_emplace(zh, en);
        }

        std::lock_guard<std::mutex> lk(this->dictMu);
        ensureReverseZhIndexLocked();

        // Split into UTF-8 codepoint slices
        std::vector<std::string> chars;
        const char* p = text.c_str();
        const char* end = p + text.size();
        while (p < end) {
            const char* next = g_utf8_next_char(p);
            if (!next || next <= p) break;
            chars.emplace_back(p, static_cast<size_t>(next - p));
            p = next;
        }

        std::ostringstream draft;
        std::vector<std::pair<std::string, std::string>> termNotes;
        std::unordered_set<std::string> seenZh;
        size_t idx = 0;
        bool needSpace = false;
        auto emitPiece = [&](const std::string& piece, bool spaceAfter) {
            if (piece.empty()) return;
            if (needSpace && !piece.empty() && piece != "," && piece != "." && piece != ";" && piece != ":") {
                draft << ' ';
            }
            draft << piece;
            needSpace = spaceAfter;
        };

        while (idx < chars.size()) {
            const std::string& ch = chars[idx];
            if (ch == "\xe3\x80\x82") {
                draft << ".";
                needSpace = true;
                ++idx;
                continue;
            }
            if (ch == "\xef\xbc\x8c") {
                draft << ",";
                needSpace = true;
                ++idx;
                continue;
            }
            if (ch == "\xef\xbc\x9b") {
                draft << ";";
                needSpace = true;
                ++idx;
                continue;
            }
            if (ch == "\xef\xbc\x9a") {
                draft << ":";
                needSpace = true;
                ++idx;
                continue;
            }
            if (ch == "\xef\xbc\x88") {  // （
                emitPiece("(", false);
                ++idx;
                continue;
            }
            if (ch == "\xef\xbc\x89") {  // ）
                draft << ")";
                needSpace = true;
                ++idx;
                continue;
            }
            if (ch == " " || ch == "\t" || ch == "\r" || ch == "\n") {
                ++idx;
                continue;
            }
            // Protect statistical expressions inside Chinese text (e.g. p < 0.01, r = -.43)
            if (ch.size() == 1 && (std::isalpha(static_cast<unsigned char>(ch[0])) || ch == "\xCE\xB1")) {
                std::string rawRest;
                for (size_t k = idx; k < chars.size() && k < idx + 28; ++k) {
                    rawRest += chars[k];
                }
                const size_t sEnd = scanStatExprSpan(rawRest, 0);
                if (sEnd > 0) {
                    emitPiece(rawRest.substr(0, sEnd), true);
                    size_t consumedBytes = 0;
                    while (idx < chars.size() && consumedBytes < sEnd) {
                        consumedBytes += chars[idx].size();
                        ++idx;
                    }
                    continue;
                }
            }
            // Protect contiguous ASCII numeric/unit spans (e.g. "500 Hz", ".05 mV", "+.5 ms", "2.5 mg/kg")
            if (ch.size() == 1 && (std::isdigit(static_cast<unsigned char>(ch[0])) || ch[0] == '.' ||
                                   ch[0] == '+' || ch[0] == '-')) {
                std::string rawRest;
                for (size_t k = idx; k < chars.size() && k < idx + 28; ++k) {
                    rawRest += chars[k];
                }
                std::string normQty;
                const size_t qEnd = scanQuantitySpan(rawRest, 0, true, &normQty);
                if (qEnd > 0) {
                    emitPiece(normQty, true);
                    size_t consumedBytes = 0;
                    while (idx < chars.size() && consumedBytes < qEnd) {
                        consumedBytes += chars[idx].size();
                        ++idx;
                    }
                    continue;
                }
            }
            bool matched = false;
            const size_t maxL = std::min<size_t>(8, chars.size() - idx);
            for (size_t L = maxL; L >= 2; --L) {
                std::string cand;
                for (size_t k = 0; k < L; ++k) cand += chars[idx + k];
                if (auto it = revUser.find(cand); it != revUser.end()) {
                    emitPiece(it->second, true);
                    if (seenZh.insert(cand).second && termNotes.size() < 8) termNotes.emplace_back(cand, it->second);
                    idx += L;
                    matched = true;
                    break;
                }
                if (const char* conn = lookupZhConnectorEn(cand)) {
                    emitPiece(conn, true);
                    if (L >= 2 && cand != "\xe4\xb8\xad\xe7\x9a\x84" && cand != "\xe9\x99\x90\xe5\x88\xb6\xe4\xba\x86" &&
                        cand != "\xe5\xae\x9e\xe7\x8e\xb0\xe4\xba\x86" && seenZh.insert(cand).second &&
                        termNotes.size() < 8) {
                        termNotes.emplace_back(cand, conn);
                    }
                    idx += L;
                    matched = true;
                    break;
                }
                if (auto it = this->zhToEnIndex.find(cand); it != this->zhToEnIndex.end()) {
                    emitPiece(it->second, true);
                    if (seenZh.insert(cand).second && termNotes.size() < 8) termNotes.emplace_back(cand, it->second);
                    idx += L;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                if (const char* conn = lookupZhConnectorEn(ch)) {
                    emitPiece(conn, true);
                } else {
                    emitPiece(ch, false);
                }
                ++idx;
            }
        }

        std::string draftStr = draft.str();
        // Lightweight clause reorder: "X of Y is Z" -> "the Y of X is Z" for simple "X的Y为/是Z" clauses.
        auto reorderOfIs = [](const std::string& input) -> std::string {
            std::string res = input;
            size_t searchPos = 0;
            while (searchPos < res.size()) {
                const size_t ofPos = res.find(" of ", searchPos);
                if (ofPos == std::string::npos) break;
                const size_t isPos = res.find(" is ", ofPos + 4);
                if (isPos == std::string::npos) break;
                // Find clause start (after sentence boundary / comma / semicolon / start)
                size_t clauseStart = 0;
                for (size_t p = ofPos; p > 0; --p) {
                    const char c = res[p - 1];
                    if (c == '.' || c == ',' || c == ';' || c == ':' || c == '(') {
                        clauseStart = p;
                        while (clauseStart < ofPos && res[clauseStart] == ' ') ++clauseStart;
                        break;
                    }
                }
                if (clauseStart < ofPos && (isPos - (ofPos + 4)) > 0 && (isPos - (ofPos + 4)) < 48 &&
                    (ofPos - clauseStart) < 48) {
                    const std::string xPart = res.substr(clauseStart, ofPos - clauseStart);
                    const std::string yPart = res.substr(ofPos + 4, isPos - (ofPos + 4));
                    if (xPart.find(" of ") == std::string::npos && yPart.find(" of ") == std::string::npos &&
                        yPart.find(',') == std::string::npos && yPart.find('.') == std::string::npos &&
                        xPart.find("the ") != 0) {
                        const std::string repl = "the " + yPart + " of " + xPart;
                        res.replace(clauseStart, isPos - clauseStart, repl);
                        searchPos = clauseStart + repl.size() + 4;
                        continue;
                    }
                }
                searchPos = ofPos + 4;
            }
            return res;
        };
        draftStr = reorderOfIs(draftStr);
        std::ostringstream out;
        if (!draftStr.empty()) {
            out << draftStr << "\n";
        }
        if (!termNotes.empty()) {
            out << "\n";
            for (const auto& [zh, en]: termNotes) {
                out << "• " << zh << " → " << en << "\n";
            }
        }
        out << "\n离线翻译仅供参考";
        return out.str();
    }

    // --- Branch B: English -> Chinese greedy n-gram (4..1) phrase translation ---
    const auto matched = matchDomainTermsInText(text, effDomain, sessionGlossary);
    std::unordered_map<std::string, std::string> domainExact;
    for (const auto& [en, zh]: matched) {
        domainExact[toLowerTrim(en)] = compactFirstChineseGloss(zh);
    }

    struct Tok {
        std::string raw;
        std::string low;
        bool isWord;
        bool isProtected;
    };
    std::vector<Tok> toks;
    size_t i = 0;
    while (i < text.size()) {
        if (std::isspace(static_cast<unsigned char>(text[i]))) {
            ++i;
            continue;
        }
        // 1. Protect statistical/math expressions like (p < 0.01), p > 0.05, n = 20, Δt = 2 ms
        if (const size_t statEnd = scanStatExprSpan(text, i); statEnd > i) {
            toks.push_back({text.substr(i, statEnd - i), "", false, true});
            i = statEnd;
            continue;
        }
        // 2. Protect numbers + SI/scientific/compound units (e.g. .05 mV, +.5 ms, r = -.43, 2.5 mg/kg, 95.5%)
        const bool prevWasProtectedNum = !toks.empty() && toks.back().isProtected;
        const bool allowSign = !prevWasProtectedNum || (i > 0 && std::isspace(static_cast<unsigned char>(text[i - 1])));
        std::string normQty;
        if (const size_t qEnd = scanQuantitySpan(text, i, allowSign, &normQty); qEnd > i) {
            toks.push_back({normQty, "", false, true});
            i = qEnd;
            continue;
        }
        // 3. Protect standalone case-sensitive scientific units (e.g. Hz, mV, mA, ms, mg/kg, μV)
        if (const size_t uEnd = scanUnitSpan(text, i); uEnd > i) {
            const std::string_view unitSv(text.data() + i, uEnd - i);
            if (isStandaloneProtectedUnit(unitSv)) {
                toks.push_back({std::string(unitSv), "", false, true});
                i = uEnd;
                continue;
            }
        }
        // 4. Normal ASCII word
        if (std::isalpha(static_cast<unsigned char>(text[i])) || text[i] == '-') {
            size_t s = i;
            while (i < text.size() && (std::isalpha(static_cast<unsigned char>(text[i])) ||
                                       std::isdigit(static_cast<unsigned char>(text[i])) || text[i] == '-')) {
                ++i;
            }
            std::string raw = text.substr(s, i - s);
            toks.push_back({raw, toLowerTrim(raw), true, false});
        } else {
            // Preserve full UTF-8 codepoints (μ, ≤, ≥, ±, ℃, etc.)
            const size_t clen = utf8CharLen(text, i);
            toks.push_back({text.substr(i, clen), text.substr(i, clen), false, false});
            i += clen;
        }
    }

    std::string draftLine;
    std::vector<std::string> glossLines;
    std::unordered_set<std::string> seenGloss;
    size_t tIdx = 0;
    while (tIdx < toks.size()) {
        if (toks[tIdx].isProtected) {
            draftLine += toks[tIdx].raw;
            ++tIdx;
            continue;
        }
        if (!toks[tIdx].isWord) {
            const std::string& p = toks[tIdx].raw;
            if (p == ".") draftLine += "。";
            else if (p == ",") draftLine += "，";
            else if (p == ";") draftLine += "；";
            else if (p == ":") draftLine += "：";
            else draftLine += p;
            ++tIdx;
            continue;
        }
        // Generic clause pattern: "no <1..3 words> was/were found" -> "未发现<...>"
        if (toks[tIdx].low == "no") {
            bool matchedNoFound = false;
            for (size_t span = 3; span <= 6 && tIdx + span < toks.size(); ++span) {
                const std::string& v1 = toks[tIdx + span - 1].low;
                const std::string& v2 = toks[tIdx + span].low;
                if ((v1 == "was" || v1 == "were") && v2 == "found") {
                    std::string nounZh;
                    bool allOk = true;
                    for (size_t m = tIdx + 1; m < tIdx + span - 1; ++m) {
                        if (!toks[m].isWord || toks[m].isProtected) {
                            allOk = false;
                            break;
                        }
                        if (const char* fn = lookupEnFunctionGloss(toks[m].low)) {
                            nounZh += fn;
                        } else if (auto entry = lookupDictionaryEntry(toks[m].low, effDomain)) {
                            nounZh += compactFirstChineseGloss(entry->meaning);
                        } else {
                            nounZh += toks[m].raw;
                        }
                    }
                    if (allOk && !nounZh.empty()) {
                        draftLine += "未发现" + nounZh;
                        tIdx += span + 1;
                        matchedNoFound = true;
                        break;
                    }
                }
            }
            if (matchedNoFound) {
                continue;
            }
        }
        bool hit = false;
        const size_t maxN = std::min<size_t>(5, toks.size() - tIdx);
        for (size_t N = maxN; N >= 1; --N) {
            bool allWords = true;
            std::string phraseLow;
            std::string phraseRaw;
            for (size_t k = 0; k < N; ++k) {
                if (!toks[tIdx + k].isWord || toks[tIdx + k].isProtected) {
                    allWords = false;
                    break;
                }
                if (k > 0) {
                    phraseLow.push_back(' ');
                    phraseRaw.push_back(' ');
                }
                phraseLow += toks[tIdx + k].low;
                phraseRaw += toks[tIdx + k].raw;
            }
            if (!allWords || phraseLow.empty()) continue;

            if (N >= 2) {
                if (const char* acadPhrase = lookupEnAcademicPhraseGloss(phraseLow)) {
                    draftLine += acadPhrase;
                    tIdx += N;
                    hit = true;
                    break;
                }
            }
            if (auto it = domainExact.find(phraseLow); it != domainExact.end()) {
                draftLine += it->second;
                tIdx += N;
                hit = true;
                break;
            }
            if (N >= 2) {
                // Multi-word lookup across 70k dict (including 25k academic phrases)
                std::lock_guard<std::mutex> lk(this->dictMu);
                ensureExternalDictLoadedLocked();
                if (auto it = this->externalDictIndex.find(phraseLow); it != this->externalDictIndex.end()) {
                    const auto& e = this->externalDictEntries[it->second];
                    const std::string shortZh = compactFirstChineseGloss(e.meaning);
                    draftLine += shortZh;
                    if (seenGloss.insert(phraseLow).second && glossLines.size() < 8) {
                        glossLines.push_back("• " + phraseLow + " → " + shortZh);
                    }
                    tIdx += N;
                    hit = true;
                    break;
                }
                continue;
            }
            // Single word: curated function/negation & academic polysemy overrides first
            if (const char* fn = lookupEnFunctionGloss(phraseLow)) {
                draftLine += fn;
                tIdx += 1;
                hit = true;
                break;
            }
            if (auto entry = lookupDictionaryEntry(phraseLow, effDomain)) {
                const std::string shortZh = compactFirstChineseGloss(entry->meaning);
                draftLine += shortZh;
                if (phraseLow.size() > 3 && seenGloss.insert(phraseLow).second && glossLines.size() < 8) {
                    glossLines.push_back("• " + phraseLow +
                                         (entry->phonetic.empty() ? "" : " " + entry->phonetic) + " → " + shortZh);
                }
                tIdx += 1;
                hit = true;
                break;
            }
        }
        if (!hit) {
            draftLine += toks[tIdx].raw;
            ++tIdx;
        }
    }

    std::ostringstream oss;
    if (!draftLine.empty()) {
        oss << draftLine << "\n";
    }
    if (!matched.empty() || !glossLines.empty()) {
        oss << "\n";
    }
    for (const auto& [en, zh]: matched) {
        if (seenGloss.insert(toLowerTrim(en)).second) {
            oss << "• " << en << " → " << zh << "\n";
        }
    }
    for (const auto& ln: glossLines) {
        oss << ln << "\n";
    }
    if (draftLine.empty() && matched.empty() && glossLines.empty()) {
        return "离线翻译仅供参考";
    }
    oss << "\n离线翻译仅供参考";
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
