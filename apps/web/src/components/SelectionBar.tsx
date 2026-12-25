import { useMemo, useState } from 'react';
import { useMutation, useQuery, useQueryClient } from '@tanstack/react-query';
import {
  Copy,
  Heart,
  HeartOff,
  Images,
  MoreHorizontal,
  Pencil,
  RefreshCw,
  RotateCw,
  Tag,
  Trash2,
  X,
} from 'lucide-react';
import type { BulkFailure, BulkResult, Media } from '@sakuya/shared';
import { api, type MediaFilters } from '../lib/api';
import { copyText } from '../lib/clipboard';
import { formatBytes } from '../lib/format';
import { mediaRemoved, patchCachedMedia } from '../lib/mediaCache';
import { TRASH_DAYS, movedToTrashMessage } from '../lib/trash';
import { toast, toastError } from './Toast';
import { Modal } from './Modal';
import { BulkConfirmDialog, type BulkChangeRow } from './BulkConfirmDialog';
import { BulkTagDialog } from './BulkTagDialog';
import { BulkRenameDialog } from './BulkRenameDialog';
import { MenuItem, MenuPanel } from './Menu';
import type { SelectionApi } from '../hooks/useSelection';

type Action = 'tags' | 'rename' | 'boards' | 'like' | 'unlike' | 'delete' | 'retag' | 'thumbnails' | 'board-remove';

function actionButton(danger?: boolean): string {
  return `flex cursor-pointer items-center gap-1.5 rounded-lg border px-3 py-[7px] text-[12.5px] font-semibold ${
    danger
      ? 'border-line text-zinc-400 hover:border-rose-500/40 hover:text-rose-400'
      : 'border-line text-zinc-300 hover:border-line-strong hover:text-zinc-100'
  }`;
}

/**
 * Floating action bar for multi-select mode.
 *
 * Every mutating action routes through `BulkConfirmDialog` first, which lists the affected
 * files one by one — a selection can span pages the grid never rendered, so a bare count is
 * not enough to know what you're about to change.
 */
export function SelectionBar({
  selection,
  filters,
  total,
  boardId,
}: {
  selection: SelectionApi;
  /** Omitted on Discover, whose feed isn't a /api/media query — "select all" is hidden there. */
  filters?: MediaFilters;
  /** Total matching the current filters — the ceiling for "select all". */
  total: number;
  /** Set inside a board view, which unlocks "remove from board". */
  boardId?: number;
}) {
  const qc = useQueryClient();
  const [action, setAction] = useState<Action | null>(null);
  const [boardTarget, setBoardTarget] = useState<{ id: number; name: string } | null>(null);
  const [menuOpen, setMenuOpen] = useState(false);

  const ids = useMemo(() => [...selection.ids], [selection.ids]);
  const idKey = ids.join(',');

  const { data: rows, error: rowsError } = useQuery({
    queryKey: ['media-by-ids', idKey],
    queryFn: () => api.mediaByIds(ids),
    enabled: action !== null && ids.length > 0,
    staleTime: 15_000,
  });
  const selected: Media[] = rows ?? [];

  const { data: boards, error: boardsError } = useQuery({
    queryKey: ['boards'],
    queryFn: api.boards,
    enabled: action === 'boards',
  });

  function close() {
    setAction(null);
    setBoardTarget(null);
  }

  /** Bulk routes report per-item failures instead of failing the whole call. */
  const report = (verb: string) => (result: BulkResult) => {
    const failed = result.failed.length;
    return `${verb} ${result.updated} file${result.updated === 1 ? '' : 's'}${failed ? ` · ${failed} skipped` : ''}`;
  };
  const files = `${ids.length} file${ids.length === 1 ? '' : 's'}`;

  const selectAll = useMutation({
    mutationFn: () => api.mediaIds(filters!),
    onSuccess: (res) => {
      selection.replace(res.ids);
      toast(`Selected ${res.ids.length} file${res.ids.length === 1 ? '' : 's'}`);
    },
  });

  // Every bulk change goes through this one mutation: the thunk does the work and resolves to the
  // toast that reports it.
  const run = useMutation({
    mutationFn: (change: () => Promise<string>) => change(),
    onSuccess: (message) => {
      toast(message);
      close();
      selection.exit();
    },
    // After a failure too: a big change goes out in parts, and the ones before it were applied.
    onSettled: () => {
      for (const key of [
        'media',
        'media-by-ids',
        'media-detail',
        'tags',
        'tags-summary',
        'boards',
        'dashboard',
        'trash',
      ]) {
        qc.invalidateQueries({ queryKey: [key] });
      }
    },
  });
  /** The files a change reached, for the lists that are edited in place instead of refetched (Discover). */
  const changed = (failed: BulkFailure[]) => {
    const skipped = new Set(failed.map((f) => f.id));
    return ids.filter((id) => !skipped.has(id));
  };
  const busy = run.isPending;

  const copyPaths = async () => {
    try {
      const items = await api.mediaByIds(ids);
      await copyText(items.map((m) => m.path).join('\n'));
      toast(`Copied ${items.length} path${items.length === 1 ? '' : 's'}`);
    } catch (err) {
      toastError(err as Error);
    }
  };

  const fromMenu = (pick: () => void) => () => {
    setMenuOpen(false);
    pick();
  };

  // Every action but the board flow needs the rows up front; that one only once a target board
  // is chosen and the confirm list renders.
  const needsRows = action !== null && (action !== 'boards' || boardTarget !== null);
  const plainRows: BulkChangeRow[] = selected.map((item) => ({ id: item.id, label: item.filename }));
  const selectedBytes = selected.reduce((sum, m) => sum + m.sizeBytes, 0);
  const allSelected = ids.length >= total && total > 0;

  return (
    <>
      <div className="fixed inset-x-0 bottom-(--dock-h) z-[60] flex justify-center px-4 pb-5">
        <div className="fade-in flex max-w-full flex-wrap items-center gap-2 rounded-xl border border-line-strong bg-zinc-900/95 px-3 py-2.5 shadow-[0_8px_30px_rgba(0,0,0,0.6)] backdrop-blur">
          <span className="px-1 text-[12.5px] font-bold text-zinc-100">
            {ids.length} selected
          </span>
          {filters && !allSelected && total > ids.length && (
            <button
              disabled={selectAll.isPending}
              onClick={() => selectAll.mutate()}
              className="cursor-pointer rounded-lg px-2 py-[7px] text-[12.5px] font-semibold text-accent hover:opacity-80 disabled:opacity-40"
            >
              Select all {total}
            </button>
          )}
          <div className="mx-1 h-5 w-px flex-none bg-zinc-700" />

          <button disabled={!ids.length} onClick={() => setAction('tags')} className={actionButton()}>
            <Tag size={14} />
            Tags
          </button>
          <button disabled={!ids.length} onClick={() => setAction('boards')} className={actionButton()}>
            <Images size={14} />
            Board
          </button>
          <button disabled={!ids.length} onClick={() => setAction('rename')} className={actionButton()}>
            <Pencil size={14} />
            Rename
          </button>
          <button disabled={!ids.length} onClick={() => setAction('like')} className={actionButton()}>
            <Heart size={14} />
            Like
          </button>
          <button disabled={!ids.length} onClick={() => setAction('delete')} className={actionButton(true)}>
            <Trash2 size={14} />
            Delete
          </button>

          <div className="relative">
            <button
              disabled={!ids.length}
              onClick={() => setMenuOpen((open) => !open)}
              title="More bulk actions"
              aria-label="More bulk actions"
              aria-expanded={menuOpen}
              className={actionButton()}
            >
              <MoreHorizontal size={14} />
            </button>
            {menuOpen && (
              <MenuPanel side="top" onClose={() => setMenuOpen(false)}>
                <MenuItem icon={<HeartOff size={13} />} label="Unlike" onClick={fromMenu(() => setAction('unlike'))} />
                {boardId !== undefined && (
                  <MenuItem
                    icon={<Images size={13} />}
                    label="Remove from this board"
                    onClick={fromMenu(() => setAction('board-remove'))}
                  />
                )}
                <MenuItem
                  icon={<RotateCw size={13} />}
                  label="AI re-tag"
                  onClick={fromMenu(() => setAction('retag'))}
                />
                <MenuItem
                  icon={<RefreshCw size={13} />}
                  label="Regenerate thumbnails"
                  onClick={fromMenu(() => setAction('thumbnails'))}
                />
                <MenuItem icon={<Copy size={13} />} label="Copy file paths" onClick={fromMenu(copyPaths)} />
              </MenuPanel>
            )}
          </div>

          <div className="mx-1 h-5 w-px flex-none bg-zinc-700" />
          <button
            onClick={selection.exit}
            title="Exit select mode (Esc)"
            className="flex cursor-pointer items-center gap-1.5 rounded-lg px-2.5 py-[7px] text-[12.5px] font-semibold text-zinc-400 hover:text-zinc-200"
          >
            <X size={14} />
            Done
          </button>
        </div>
      </div>

      {/* Every dialog below waits for the real rows so the change list is never a guess. */}
      {needsRows && !rows && <LoadingDialog error={rowsError} onCancel={close} />}

      {action === 'tags' && rows && (
        <BulkTagDialog
          ids={ids}
          selected={selected}
          libraryId={filters?.libraryId}
          busy={busy}
          onApply={(body) => run.mutate(() => api.tagsBatch({ ids, ...body }).then(report('Tagged')))}
          onCancel={close}
        />
      )}

      {action === 'rename' && rows && (
        <BulkRenameDialog
          selected={selected}
          busy={busy}
          onApply={(items) => run.mutate(() => api.renameBatch(items).then(report('Renamed')))}
          onCancel={close}
        />
      )}

      {action === 'boards' &&
        (boardTarget && rows ? (
          <BulkConfirmDialog
            title={`Add ${files} to “${boardTarget.name}”?`}
            summary={`Files already on the board are left as they are. Nothing is moved or copied on disk.`}
            rows={plainRows}
            confirmLabel="Add to board"
            busy={busy}
            onConfirm={() =>
              run.mutate(() =>
                api.addToBoard(boardTarget.id, ids).then((board) => `Added ${ids.length} to ${board.name}`),
              )
            }
            onCancel={() => setBoardTarget(null)}
          />
        ) : (
          <BoardPicker
            boards={boards}
            error={boardsError}
            onPick={setBoardTarget}
            onCancel={close}
          />
        ))}

      {action === 'board-remove' && rows && (
        <BulkConfirmDialog
          title={`Remove ${files} from this board?`}
          summary="The files stay in their libraries — only the board membership is removed."
          rows={plainRows}
          confirmLabel="Remove from board"
          busy={busy}
          onConfirm={() =>
            run.mutate(() =>
              api.removeFromBoardBatch(boardId!, ids).then((board) => `Removed ${ids.length} from ${board.name}`),
            )
          }
          onCancel={close}
        />
      )}

      {(action === 'like' || action === 'unlike') && rows && (
        <BulkConfirmDialog
          title={`${action === 'like' ? 'Like' : 'Unlike'} ${files}?`}
          summary={
            action === 'like'
              ? 'Liked media shows up in the Likes library and under the liked filter.'
              : 'These files will be removed from the Likes library.'
          }
          rows={selected.map((item) => ({
            id: item.id,
            label: item.filename,
            detail: item.liked === (action === 'like') ? 'already ' + (item.liked ? 'liked' : 'unliked') : undefined,
          }))}
          confirmLabel={action === 'like' ? 'Like all' : 'Unlike all'}
          busy={busy}
          onConfirm={() =>
            run.mutate(() =>
              api.likeBatch(ids, action === 'like').then((result) => {
                patchCachedMedia(qc, changed(result.failed), { liked: action === 'like' });
                return report(action === 'like' ? 'Liked' : 'Unliked')(result);
              }),
            )
          }
          onCancel={close}
        />
      )}

      {action === 'retag' && rows && (
        <BulkConfirmDialog
          title={`Re-tag ${files} with AI?`}
          summary="Queues a tagging job. Existing AI tags are replaced; tags you added by hand are kept."
          rows={plainRows}
          confirmLabel="Queue tagging"
          busy={busy}
          onConfirm={() => run.mutate(() => api.retagBatch(ids).then(() => `Queued AI tagging for ${files}`))}
          onCancel={close}
        />
      )}

      {action === 'thumbnails' && rows && (
        <BulkConfirmDialog
          title={`Regenerate ${ids.length} thumbnail${ids.length === 1 ? '' : 's'}?`}
          summary="Queues a job that re-renders the preview image for each file. The files themselves aren't touched."
          rows={plainRows}
          confirmLabel="Queue regeneration"
          busy={busy}
          onConfirm={() =>
            run.mutate(() => api.thumbnailsBatch(ids).then(() => `Queued thumbnail regeneration for ${files}`))
          }
          onCancel={close}
        />
      )}

      {action === 'delete' && rows && (
        <BulkConfirmDialog
          title={`Move ${files} to Trash?`}
          summary={
            <span>
              {formatBytes(selectedBytes)} moves to the Trash with their tags, likes and board memberships. You can
              restore them from Settings › Storage for {TRASH_DAYS} days, then they are deleted for good.
            </span>
          }
          rows={selected.map((item) => ({
            id: item.id,
            label: item.filename,
            detail: `${item.libraryName ?? ''} · ${formatBytes(item.sizeBytes)}`,
          }))}
          confirmLabel="Move to Trash"
          danger
          busy={busy}
          onConfirm={() =>
            run.mutate(() =>
              api.deleteMediaBatch(ids).then((res) => {
                mediaRemoved(qc, changed(res.failed));
                return movedToTrashMessage(res.deleted, res.failed);
              }),
            )
          }
          onCancel={close}
        />
      )}
    </>
  );
}

function LoadingDialog({ error, onCancel }: { error: Error | null; onCancel: () => void }) {
  return (
    <Modal
      label="Loading selection"
      onClose={onCancel}
      className="max-w-[420px] rounded-xl border border-line bg-surface px-6 py-5 text-[12.5px] text-zinc-400"
    >
      {error ? `The selected files could not be loaded: ${error.message}` : 'Loading selection…'}
    </Modal>
  );
}

function BoardPicker({
  boards,
  error,
  onPick,
  onCancel,
}: {
  boards: { id: number; name: string; itemCount: number }[] | undefined;
  error: Error | null;
  onPick: (board: { id: number; name: string }) => void;
  onCancel: () => void;
}) {
  const qc = useQueryClient();
  const [newName, setNewName] = useState('');

  const createMutation = useMutation({
    mutationFn: (name: string) => api.createBoard(name),
    onSuccess: (board) => {
      qc.invalidateQueries({ queryKey: ['boards'] });
      onPick({ id: board.id, name: board.name });
    },
  });

  return (
    <Modal
      label="Add to board"
      onClose={onCancel}
      className="flex max-h-[70vh] w-full max-w-[420px] flex-col rounded-xl border border-line bg-surface p-5"
    >
      <div className="mb-3 text-[15px] font-bold">Add to board</div>
      <div className="min-h-0 flex-1 overflow-y-auto rounded-lg border border-line bg-zinc-900/40">
        {!boards?.length && (
          <div className="px-3 py-3 text-[11.5px] text-zinc-600">
            {boards
              ? 'No boards yet — create one below.'
              : error
                ? `Your boards could not be loaded: ${error.message}`
                : 'Loading your boards…'}
          </div>
        )}
        {boards?.map((board) => (
          <button
            type="button"
            key={board.id}
            onClick={() => onPick({ id: board.id, name: board.name })}
            className="flex w-full cursor-pointer items-center justify-between border-b border-line/60 px-3 py-2 last:border-b-0 hover:bg-white/5"
          >
            <span className="truncate text-[12.5px] font-semibold text-zinc-200">{board.name}</span>
            <span className="flex-none text-[11px] text-zinc-500">{board.itemCount}</span>
          </button>
        ))}
      </div>
      <div className="mt-3 flex gap-2">
        <input
          value={newName}
          onChange={(e) => setNewName(e.target.value)}
          onKeyDown={(e) => {
            if (e.key === 'Enter' && newName.trim()) createMutation.mutate(newName.trim());
          }}
          placeholder="New board name"
          aria-label="New board name"
          className="flex-1 rounded-field border border-line bg-zinc-900 px-3 py-[7px] text-[13px] text-zinc-100 outline-none placeholder:text-zinc-500 focus:border-line-hover"
        />
        <button
          disabled={!newName.trim() || createMutation.isPending}
          onClick={() => createMutation.mutate(newName.trim())}
          className="cursor-pointer rounded-btn bg-accent px-4 py-[7px] text-[12.5px] font-semibold text-white disabled:opacity-40"
        >
          Create
        </button>
      </div>
    </Modal>
  );
}
