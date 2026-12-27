export interface EngineOptions {
    timeout: number;
    node_limit: number;
}

export interface EngineResult {
    move: number;
    score: number;
    depth: number;
    nodes: number;
    evals: number;
    hits: number;
    leaf_hits: number;
    proof: number;
    elapsed_ms: number;
    interrupted: boolean;
}

// 健康检查只反映服务是否可达，与某一次搜索是否成功无关
export async function checkHealth(signal: AbortSignal): Promise<boolean> {
    const response = await fetch('/api/health', { cache: 'no-store', signal });
    return response.ok && (await response.json())?.status === 'ok';
}

export async function think(
    board: readonly number[],
    options: EngineOptions,
    signal: AbortSignal,
): Promise<EngineResult> {
    const response = await fetch('/api/think', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ board, ...options }),
        signal,
    });
    const data = await response.json().catch(() => null);
    if (!response.ok)
        throw new Error(data?.error || `请求失败（HTTP ${response.status}），请检查引擎服务`);
    if (!data || !Number.isInteger(data.move) || board[data.move] !== 0)
        throw new Error('引擎未返回合法落点');
    return data;
}
