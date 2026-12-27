import { useState } from 'react';
import type { EngineOptions } from './api';

// 保留输入原文，允许用户暂时清空输入框，只有非负安全整数可以提交给引擎
function useLimit(initial: string) {
    const [value, setValue] = useState(initial);
    const n = Number(value);
    const parsed = /^\d+$/.test(value) && Number.isSafeInteger(n) ? n : null;
    return { value, onChange: setValue, parsed };
}

export function useLimits() {
    const time = useLimit('500');
    const nodes = useLimit('0');
    const options: EngineOptions | null = time.parsed !== null && nodes.parsed !== null
        ? { timeout: time.parsed, node_limit: nodes.parsed }
        : null;
    return { time, nodes, options };
}

export type Limit = ReturnType<typeof useLimit>;
export type Limits = ReturnType<typeof useLimits>;
