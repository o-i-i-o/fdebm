#ifndef OPERATIONRESULT_H
#define OPERATIONRESULT_H

// Finished 信号中的保留退出码：事务被取消。
// 取消既不是成功也不是失败，调用方必须单独处理，避免把用户取消显示成“操作失败”。
constexpr int kOperationCanceledExitCode = -2;

#endif // OPERATIONRESULT_H
