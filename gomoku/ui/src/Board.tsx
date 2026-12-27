import { Fragment } from 'react';
import { SIZE, type Position } from './game';
import './Board.css';

type Props = {
    position: Position;
    playable: boolean;
    onPlay: (pos: number) => void;
};

const axis = Array.from({ length: SIZE }, (_, i) => i);
const stars = new Set([48, 56, 112, 168, 176]);

export function Board({ position, playable, onPlay }: Props) {
    return (<div className="board">
        {axis.map(i => {
            const offset = `${100 * (i + 1) / (SIZE + 1)}%`;
            return (
                <Fragment key={i}>
                    {/* 配置横线 */}
                    <div className="rank" style={{ top: offset }}>
                        <span>{SIZE - i}</span>
                    </div>
                    {/* 配置竖线 */}
                    <div className="file" style={{ left: offset }}>
                        <span>{String.fromCharCode(65 + i)}</span>
                    </div>
                </Fragment>
            );
        })}
        <div className="intersections" data-side={position.turn}>
            {position.board.map((cell, pos) => {
                return (
                    <button
                        key={pos}
                        type="button"
                        className="intersection"
                        disabled={!playable || cell !== 0}
                        onClick={() => onPlay(pos)}>
                        {stars.has(pos) && <span className="star" />}
                        {cell !== 0 && (
                            <span className="stone" data-side={cell}>
                                {position.winning.has(pos)
                                    ? <i className="win" />
                                    : pos === position.last && <i className="last" />}
                            </span>
                        )}
                    </button>
                );
            })}
        </div>
    </div>);
}
