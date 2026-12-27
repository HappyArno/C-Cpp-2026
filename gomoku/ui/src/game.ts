export const SIZE = 15;
export const BLACK = 1;
export const WHITE = 2;
export type Side = typeof BLACK | typeof WHITE;

// 通过棋子数推断轮到哪一方了
export function sideAtPly(ply: number): Side {
    return ply % 2 === 0 ? BLACK : WHITE;
}

// 一维整数坐标转二维字符串坐标
export function coordinate(pos: number): string {
    const col = String.fromCharCode(65 + pos % SIZE);
    return col + (SIZE - Math.floor(pos / SIZE));
}

// 检查最后一手是否胜利，胜利的话返回胜利棋子的集合
function winningStones(board: readonly number[], pos: number): Set<number> {
    const row = Math.floor(pos / SIZE);
    const col = pos % SIZE;
    const winning = new Set<number>();
    for (const [dr, dc] of [[1, 0], [0, 1], [1, 1], [1, -1]]) {
        const line = [pos];
        for (const direction of [-1, 1]) {
            let r = row + dr * direction;
            let c = col + dc * direction;
            while (r >= 0 && r < SIZE && c >= 0 && c < SIZE && board[r * SIZE + c] === board[pos]) {
                line.push(r * SIZE + c);
                r += dr * direction;
                c += dc * direction;
            }
        }
        if (line.length >= 5)
            line.forEach(p => winning.add(p));
    }
    return winning;
}

// 通过棋谱算出局面
export function positionFromMoves(moves: readonly { pos: number }[]) {
    const board = Array<number>(SIZE * SIZE).fill(0);
    moves.forEach(({ pos }, i) => { board[pos] = sideAtPly(i); });
    const last = moves.at(-1)?.pos;
    const winning = last === undefined ? new Set<number>() : winningStones(board, last);
    const winner = winning.size ? sideAtPly(moves.length - 1) : null;
    const over = winner !== null || moves.length === board.length;
    return { board, last, winning, winner, over, turn: sideAtPly(moves.length) };
}

export type Position = ReturnType<typeof positionFromMoves>;
