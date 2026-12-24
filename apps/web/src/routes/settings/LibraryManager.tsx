import { useRef, useState } from 'react';
import { useMutation, useQuery, useQueryClient } from '@tanstack/react-query';
import { Pencil, X, Upload, RotateCw, ChevronUp, ChevronDown, Check } from 'lucide-react';
import { api, thumbUrl, libraryCoverUrl } from '../../lib/api';
import { toast } from '../../components/Toast';
import { ConfirmDialog } from '../../components/ConfirmDialog';
import { Modal } from '../../components/Modal';
import { refetchAllMedia } from '../../lib/mediaCache';
import { INTERVAL_OPTIONS, ScheduleSelect, scheduleToValue, valueToPatch, type SelectValue } from './JobSchedules';
import type { Folder, LibraryWithStats } from '@sakuya/shared';

const FOLDER_STATUS_COLOR: Record<string, string> = {
  indexed: 'text-green-500',
  scanning: 'text-amber-500',
  pending: 'text-zinc-500',
  error: 'text-red-500',
};

export function LibraryManager() {
  const queryClient = useQueryClient();
  const { data: libraries } = useQuery({ queryKey: ['libraries'], queryFn: api.libraries });
  const [newName, setNewName] = useState('');
  const [newType, setNewType] = useState('mixed');

  const invalidate = () => {
    queryClient.invalidateQueries({ queryKey: ['libraries'] });
    queryClient.invalidateQueries({ queryKey: ['dashboard'] });
  };

  const createMutation = useMutation({
    mutationFn: () => api.createLibrary({ name: newName.trim(), type: newType }),
    onSuccess: () => {
      setNewName('');
      invalidate();
      toast('Library created. Add a folder to fill it.');
    },
  });

  const reorderMutation = useMutation({
    mutationFn: (ids: number[]) => api.reorderLibraries(ids),
    onSuccess: () => invalidate(),
  });

  // Swap a library with its neighbour and persist the whole list's new order.
  const move = (index: number, delta: number) => {
    const ids = (libraries ?? []).map((l) => l.id);
    const target = index + delta;
    if (target < 0 || target >= ids.length) return;
    [ids[index], ids[target]] = [ids[target], ids[index]];
    reorderMutation.mutate(ids);
  };

  return (
    <div>
      {(libraries ?? []).map((lib, i) => (
        <LibraryCard
          key={lib.id}
          lib={lib}
          onChanged={invalidate}
          onMove={(delta) => move(i, delta)}
          canMoveUp={i > 0}
          canMoveDown={i < (libraries?.length ?? 0) - 1}
        />
      ))}
      <div className="rounded-panel border border-dashed border-line p-4">
        <div className="mb-2.5 text-[13.5px] font-bold">New library</div>
        <form
          className="flex flex-wrap gap-2"
          onSubmit={(e) => {
            e.preventDefault();
            if (newName.trim() && !createMutation.isPending) createMutation.mutate();
          }}
        >
          <input
            value={newName}
            maxLength={120}
            onChange={(e) => setNewName(e.target.value)}
            placeholder="Library name"
            aria-label="New library name"
            className="min-w-[160px] flex-1 rounded-field border border-line bg-zinc-900 px-3 py-[7px] text-[13px] text-zinc-100 outline-none placeholder:text-zinc-500"
          />
          <select
            aria-label="New library type"
            value={newType}
            onChange={(e) => setNewType(e.target.value)}
            className="rounded-field border border-line bg-zinc-900 px-2 py-[7px] text-[13px] text-zinc-100 outline-none"
          >
            <option value="mixed">Mixed</option>
            <option value="image">Images</option>
            <option value="video">Videos</option>
          </select>
          <button
            type="submit"
            disabled={!newName.trim() || createMutation.isPending}
            className="cursor-pointer rounded-btn bg-accent px-4 py-[7px] text-[12.5px] font-semibold text-white disabled:opacity-40"
          >
            Create
          </button>
        </form>
      </div>
    </div>
  );
}

function LibraryCard({
  lib,
  onChanged,
  onMove,
  canMoveUp,
  canMoveDown,
}: {
  lib: LibraryWithStats;
  onChanged: () => void;
  onMove: (delta: number) => void;
  canMoveUp: boolean;
  canMoveDown: boolean;
}) {
  const queryClient = useQueryClient();
  const [folderInput, setFolderInput] = useState('');
  const [showFolderInput, setShowFolderInput] = useState(false);
  const [showThumbPicker, setShowThumbPicker] = useState(false);
  const [renaming, setRenaming] = useState<string | null>(null);
  const [thumbBust, setThumbBust] = useState(0);
  const [removing, setRemoving] = useState<Folder | 'library' | null>(null);
  const { data: schedules } = useQuery({ queryKey: ['job-schedules'], queryFn: api.jobSchedules });

  const ownScan = scheduleToValue(schedules?.perLibrary[lib.id]?.scan, 'per-library');
  const globalScan = schedules?.globals.scan;
  const globalInterval = globalScan?.mode === 'interval' && INTERVAL_OPTIONS.find((o) => o.minutes === globalScan.intervalMinutes);

  const scanMutation = useMutation({
    mutationFn: () => api.scanLibrary(lib.id),
    onSuccess: () => toast(`Scan started: ${lib.name}`),
  });
  const autoScanMutation = useMutation({
    mutationFn: (next: SelectValue) => api.updateJobSchedule(valueToPatch(next, 'scan', lib.id)),
    onSuccess: () => {
      queryClient.invalidateQueries({ queryKey: ['job-schedules'] });
      onChanged();
      toast('Auto-scan updated');
    },
  });
  const addFolderMutation = useMutation({
    mutationFn: () => api.addFolder(lib.id, folderInput.trim()),
    onSuccess: () => {
      setFolderInput('');
      setShowFolderInput(false);
      onChanged();
      // Nothing in it shows until it is scanned, and there is no other reason to add one.
      scanMutation.mutate();
    },
  });
  const removeFolderMutation = useMutation({
    mutationFn: (folderId: number) => api.removeFolder(folderId),
    onSuccess: () => {
      refetchAllMedia(queryClient);
      toast('Folder removed');
    },
  });
  const renameMutation = useMutation({
    mutationFn: (name: string) => api.updateLibrary(lib.id, { name }),
    onSuccess: () => {
      setRenaming(null);
      onChanged();
      toast('Library renamed');
    },
  });
  const submitRename = () => {
    const name = renaming?.trim();
    if (!name || name === lib.name) return setRenaming(null);
    renameMutation.mutate(name);
  };
  const deleteMutation = useMutation({
    mutationFn: () => api.deleteLibrary(lib.id),
    onSuccess: () => {
      refetchAllMedia(queryClient);
      toast(`Library deleted: ${lib.name}`);
    },
  });

  // A large library takes a while to go, and until then its card must not look like it can be used.
  const deleting = deleteMutation.isPending;

  return (
    <div
      // React 18 passes `inert` through but its types don't know it.
      {...(deleting && { inert: '' })}
      className={`mb-2.5 rounded-panel border border-line bg-surface p-4 glass:bg-white/[0.03] ${deleting ? 'opacity-50' : ''}`}
    >
      <div className="mb-2.5 flex flex-wrap items-center gap-2.5">
        <div className="flex min-w-[150px] flex-1 items-center gap-2.5">
          <button
            type="button"
            className="group relative h-10 w-10 flex-none cursor-pointer overflow-hidden rounded-lg bg-zinc-900"
            title="Edit thumbnail"
            aria-label={`Edit the thumbnail of ${lib.name}`}
            onClick={() => setShowThumbPicker(true)}
          >
            {lib.customImagePath ? (
              <img src={libraryCoverUrl(lib.id, thumbBust)} alt="" className="h-full w-full object-cover" />
            ) : (
              lib.thumbMediaId && (
                <img src={thumbUrl(lib.thumbMediaId, thumbBust)} alt="" className="h-full w-full object-cover" />
              )
            )}
            <div className="absolute inset-0 flex items-center justify-center bg-black/60 text-zinc-100 opacity-0 transition-opacity group-hover:opacity-100 group-focus-visible:opacity-100">
              <Pencil size={12} />
            </div>
          </button>
          <div className="min-w-0 flex-1">
            {renaming === null ? (
              <button
                type="button"
                className="group/name flex max-w-full cursor-pointer items-center gap-1.5 text-left text-sm font-bold"
                title="Rename library"
                onClick={() => setRenaming(lib.name)}
              >
                <span className="truncate">{lib.name}</span>
                <Pencil
                  size={11}
                  className="flex-none text-zinc-600 opacity-0 group-hover/name:opacity-100 group-focus-visible/name:opacity-100 pointer-coarse:opacity-100"
                />
              </button>
            ) : (
              <div className="flex items-center gap-1.5">
                <input
                  autoFocus
                  aria-label="Library name"
                  maxLength={120}
                  value={renaming}
                  disabled={renameMutation.isPending}
                  onChange={(e) => setRenaming(e.target.value)}
                  onBlur={submitRename}
                  onKeyDown={(e) => {
                    if (e.key === 'Enter') submitRename();
                    if (e.key === 'Escape') setRenaming(null);
                  }}
                  className="w-full max-w-[240px] rounded-[6px] border border-line-strong bg-zinc-900 px-2 py-[3px] text-sm font-bold text-zinc-100 outline-none"
                />
                <button
                  type="button"
                  title="Save name"
                  className="cursor-pointer text-zinc-500 hover:text-zinc-200"
                  onMouseDown={(e) => e.preventDefault()}
                  onClick={submitRename}
                >
                  <Check size={14} />
                </button>
              </div>
            )}
            <div className="text-[11.5px] text-zinc-500 first-letter:uppercase">
              {deleting ? 'Deleting…' : `${lib.type} library · ${lib.itemCount.toLocaleString()} item${lib.itemCount === 1 ? '' : 's'}`}
            </div>
          </div>
        </div>
        <div className="flex flex-none flex-col">
          <button
            disabled={!canMoveUp}
            title="Move up"
            onClick={() => onMove(-1)}
            className="cursor-pointer text-zinc-600 hover:text-zinc-200 disabled:cursor-default disabled:opacity-25"
          >
            <ChevronUp size={15} />
          </button>
          <button
            disabled={!canMoveDown}
            title="Move down"
            onClick={() => onMove(1)}
            className="cursor-pointer text-zinc-600 hover:text-zinc-200 disabled:cursor-default disabled:opacity-25"
          >
            <ChevronDown size={15} />
          </button>
        </div>
        <button
          type="button"
          disabled={scanMutation.isPending}
          className="cursor-pointer rounded-btn border border-line px-3 py-1.5 text-[12.5px] font-semibold text-zinc-400 hover:text-zinc-200 disabled:opacity-40"
          onClick={() => scanMutation.mutate()}
        >
          Scan
        </button>
        <button
          type="button"
          className="cursor-pointer rounded-btn border border-transparent px-2 py-1.5 text-[12.5px] font-semibold text-zinc-600 hover:text-red-400"
          title="Delete library"
          onClick={() => setRemoving('library')}
        >
          <X size={15} />
        </button>
      </div>
      <div className="flex flex-col gap-1.5">
        {lib.folders.map((folder) => (
          <div
            key={folder.id}
            className="flex items-center justify-between rounded-field border border-line bg-zinc-900 px-2.5 py-[7px] text-[12.5px]"
          >
            <span className="truncate font-mono text-zinc-300" title={folder.path}>
              {folder.path}
            </span>
            <div className="flex flex-none items-center gap-2.5 pl-3">
              <span
                className={`text-[11px] font-bold tracking-[0.3px] capitalize ${FOLDER_STATUS_COLOR[folder.status] ?? 'text-zinc-400'}`}
              >
                {folder.status}
              </span>
              <button
                type="button"
                title="Remove folder"
                disabled={removeFolderMutation.isPending}
                className="cursor-pointer text-zinc-500 hover:text-red-400 disabled:opacity-40"
                onClick={() => setRemoving(folder)}
              >
                <X size={14} />
              </button>
            </div>
          </div>
        ))}
      </div>
      {showFolderInput ? (
        <div className="mt-2 flex gap-2">
          <input
            autoFocus
            value={folderInput}
            onChange={(e) => setFolderInput(e.target.value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter' && folderInput.trim() && !addFolderMutation.isPending) addFolderMutation.mutate();
              if (e.key === 'Escape') setShowFolderInput(false);
            }}
            placeholder="/absolute/path/to/folder"
            aria-label={`Folder to add to ${lib.name}`}
            className="min-w-0 flex-1 rounded-field border border-line bg-zinc-900 px-2.5 py-[7px] font-mono text-[12.5px] text-zinc-100 outline-none placeholder:text-zinc-600"
          />
          <button
            disabled={!folderInput.trim() || addFolderMutation.isPending}
            onClick={() => addFolderMutation.mutate()}
            className="cursor-pointer rounded-btn bg-accent px-3 py-[7px] text-[12px] font-semibold text-white disabled:opacity-40"
          >
            Add
          </button>
        </div>
      ) : (
        <button
          type="button"
          className="mt-2 cursor-pointer text-[12.5px] font-semibold text-accent"
          onClick={() => setShowFolderInput(true)}
        >
          + Add folder
        </button>
      )}
      <div className="mt-3 flex flex-wrap items-center gap-2.5 border-t border-line pt-3">
        <span className="text-[12px] text-zinc-500">Auto-scan</span>
        <ScheduleSelect
          label={`Auto-scan ${lib.name}`}
          value={ownScan}
          disabled={!schedules || autoScanMutation.isPending}
          onChange={(next) => autoScanMutation.mutate(next)}
          showInherit
          showAfterScan={false}
        />
        {schedules && ownScan === 'inherit' && (
          <span className="text-[11px] text-zinc-600">
            The global schedule is {globalInterval ? `every ${globalInterval.label}` : 'off'}
          </span>
        )}
      </div>
      {removing === 'library' && (
        <ConfirmDialog
          danger
          title={`Delete “${lib.name}”?`}
          confirmLabel="Delete library"
          body={
            <>
              {lib.itemCount.toLocaleString()} items leave Sakuya, along with their tags, likes and places in boards. Files
              uploaded to this library are deleted from disk for good; files in its folders are not touched.
            </>
          }
          onCancel={() => setRemoving(null)}
          onConfirm={() => {
            setRemoving(null);
            deleteMutation.mutate();
          }}
        />
      )}
      {removing && removing !== 'library' && (
        <ConfirmDialog
          danger
          title="Remove this folder?"
          confirmLabel="Remove folder"
          body={
            <>
              Sakuya forgets everything it found in <span className="break-all text-zinc-300">{removing.path}</span>: tags,
              likes and places in boards are lost, and adding the folder again does not bring them back. The files stay on
              disk.
            </>
          }
          onCancel={() => setRemoving(null)}
          onConfirm={() => {
            setRemoving(null);
            removeFolderMutation.mutate(removing.id);
          }}
        />
      )}
      {showThumbPicker && (
        <ThumbnailPickerModal
          lib={lib}
          onClose={() => setShowThumbPicker(false)}
          onChanged={() => {
            onChanged();
            setThumbBust((b) => b + 1);
          }}
        />
      )}
    </div>
  );
}

function ThumbnailPickerModal({
  lib,
  onClose,
  onChanged,
}: {
  lib: LibraryWithStats;
  onClose: () => void;
  onChanged: () => void;
}) {
  const [bust, setBust] = useState(0);
  const fileInputRef = useRef<HTMLInputElement>(null);
  const { data: media } = useQuery({
    queryKey: ['media', 'thumb-picker', lib.id],
    queryFn: () => api.mediaList({ libraryId: lib.id, tags: [], q: [], sort: 'recent', dir: 'desc', seed: 1 }),
  });

  const setThumbMutation = useMutation({
    mutationFn: (mediaId: number | null) => api.updateLibrary(lib.id, { thumbnailMediaId: mediaId }),
    onSuccess: () => {
      onChanged();
      toast('Library thumbnail updated');
    },
  });

  const regenerateMutation = useMutation({
    mutationFn: (mediaId: number) => api.regenerateThumbnail(mediaId),
    onSuccess: () => {
      setBust((b) => b + 1);
      onChanged();
      toast('Thumbnail regenerated');
    },
  });

  const uploadCoverMutation = useMutation({
    mutationFn: (file: File) => api.uploadLibraryCover(lib.id, file),
    onSuccess: () => {
      setBust((b) => b + 1);
      onChanged();
      toast('Custom cover uploaded');
    },
  });

  const removeCoverMutation = useMutation({
    mutationFn: () => api.removeLibraryCover(lib.id),
    onSuccess: () => {
      setBust((b) => b + 1);
      onChanged();
      toast('Custom cover removed');
    },
  });

  const currentThumbId = lib.thumbMediaId;

  return (
    <Modal
      label="Library thumbnail"
      onClose={onClose}
      className="flex max-h-[80vh] w-full max-w-[560px] flex-col rounded-xl border border-line bg-surface p-5"
    >
      <div className="mb-1 flex items-center justify-between">
        <div className="text-[15px] font-bold">Library thumbnail</div>
        <button type="button" aria-label="Close" className="cursor-pointer text-zinc-500 hover:text-zinc-200" onClick={onClose}>
          <X size={16} />
        </button>
      </div>
      <div className="mb-3.5 text-[12.5px] text-zinc-500">
        {lib.customImagePath
          ? 'A custom cover is set. It stays fixed until removed — pick a media item or remove it to auto-update again.'
          : 'Pick a media item as the cover, upload a custom image, or force-regenerate the current thumbnail.'}
      </div>
      <input
        ref={fileInputRef}
        type="file"
        accept="image/*"
        className="hidden"
        onChange={(e) => {
          const file = e.target.files?.[0];
          if (file) uploadCoverMutation.mutate(file);
          e.target.value = '';
        }}
      />
      <div className="mb-3.5 flex flex-wrap gap-2">
        <button
          disabled={uploadCoverMutation.isPending}
          onClick={() => fileInputRef.current?.click()}
          className="flex items-center gap-1.5 cursor-pointer rounded-btn border border-line px-3 py-1.5 text-[12px] font-semibold text-zinc-300 hover:text-zinc-100 disabled:opacity-40"
        >
          <Upload size={13} /> Upload custom image
        </button>
        {lib.customImagePath && (
          <button
            disabled={removeCoverMutation.isPending}
            onClick={() => removeCoverMutation.mutate()}
            className="cursor-pointer rounded-btn border border-line px-3 py-1.5 text-[12px] font-semibold text-rose-400 hover:text-rose-300 disabled:opacity-40"
          >
            Remove custom image
          </button>
        )}
        <button
          disabled={!currentThumbId || regenerateMutation.isPending}
          onClick={() => currentThumbId && regenerateMutation.mutate(currentThumbId)}
          className="flex items-center gap-1.5 cursor-pointer rounded-btn border border-line px-3 py-1.5 text-[12px] font-semibold text-zinc-300 hover:text-zinc-100 disabled:opacity-40"
        >
          <RotateCw size={13} /> Regenerate current thumbnail
        </button>
        <button
          disabled={lib.thumbnailMediaId === null || setThumbMutation.isPending}
          onClick={() => setThumbMutation.mutate(null)}
          className="cursor-pointer rounded-btn border border-line px-3 py-1.5 text-[12px] font-semibold text-zinc-300 hover:text-zinc-100 disabled:opacity-40"
        >
          Use latest media
        </button>
      </div>
      <div className="grid flex-1 grid-cols-3 gap-2 overflow-y-auto sm:grid-cols-5">
        {(media?.items ?? []).map((m) => (
          <button
            type="button"
            key={m.id}
            title={m.filename}
            aria-pressed={currentThumbId === m.id}
            onClick={() => setThumbMutation.mutate(m.id)}
            className={`relative aspect-square cursor-pointer overflow-hidden rounded-lg border-2 ${
              currentThumbId === m.id ? 'border-accent' : 'border-transparent hover:border-line-strong'
            }`}
          >
            <img src={thumbUrl(m.id, bust)} alt="" loading="lazy" decoding="async" className="h-full w-full object-cover" />
          </button>
        ))}
        {media && media.items.length === 0 && (
          <div className="col-span-full py-6 text-center text-[12.5px] text-zinc-600">No media in this library yet.</div>
        )}
      </div>
    </Modal>
  );
}
