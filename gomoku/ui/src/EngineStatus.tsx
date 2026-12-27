import { useEffect, useState } from 'react';
import { checkHealth } from './api';

const onlineIntervalMs = 3000;
const timeoutMs = 1000;
const retryIntervalMs = 3000;

const labels = {
    checking: '正在检测引擎',
    online: '引擎在线',
    offline: '引擎未连接',
};

export function EngineStatus({ searchFailed }: { searchFailed: boolean }) {
    const [status, setStatus] = useState<keyof typeof labels>('checking');
    const [attempt, setAttempt] = useState(0); // 用于触发重新渲染和useEffect检查

    useEffect(() => {
        let active: AbortController | undefined; // 用于主动取消当前请求
        let timer: number | undefined; // 启动下一次检测的计时器
        function cancel() {
            window.clearTimeout(timer);
            active?.abort();
        }
        async function check() {
            cancel();
            if (document.hidden) // 网页进入后台不再检测
                return;
            active = new AbortController();
            const cancelSignal = active.signal; // 手动取消信号
            const timeoutSignal = AbortSignal.timeout(timeoutMs); // 超时取消信号
            const signal = AbortSignal.any([cancelSignal, timeoutSignal]);
            const ok = await checkHealth(signal).catch(() => false);
            if (cancelSignal.aborted) // 主动取消的请求不提交结果
                return;
            setStatus(ok ? 'online' : 'offline');
            timer = window.setTimeout(check, ok ? onlineIntervalMs : retryIntervalMs);
        }
        void check();
        document.addEventListener('visibilitychange', check);
        return () => {
            document.removeEventListener('visibilitychange', check);
            cancel();
        };
    }, [attempt, searchFailed]);

    function retry() {
        setStatus('checking');
        setAttempt(n => n + 1);
    }

    return (<div className="engine-health" data-status={status}>
        <span role="status">{labels[status]}</span>
        {status === 'offline' && (
            <button type="button" className="control" onClick={retry}>重新检测</button>
        )}
    </div>);
}
