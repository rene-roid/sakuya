import { useMutation, useQueryClient } from '@tanstack/react-query';
import { Heart } from 'lucide-react';
import { api } from '../lib/api';
import { patchCachedMedia, refetchMediaLists } from '../lib/mediaCache';

export function HeartButton({
  mediaId,
  liked,
  size = 'md',
}: {
  mediaId: number;
  liked: boolean;
  size?: 'sm' | 'md' | 'lg';
}) {
  const queryClient = useQueryClient();
  const mutation = useMutation({
    mutationFn: (next: boolean) => api.likeMedia(mediaId, next),
    onSuccess: (detail) => {
      queryClient.setQueryData(['media-detail', detail.id], detail);
      patchCachedMedia(queryClient, detail.id, { liked: detail.liked, likedAt: detail.likedAt });
      refetchMediaLists(queryClient, (filters) => !!filters.liked);
      // Only the liked count and cover need the server; the rows were patched above.
      queryClient.invalidateQueries({ queryKey: ['dashboard'] });
    },
  });

  const dimSize = size === 'lg' ? 20 : size === 'sm' ? 13 : 16;

  return (
    <button
      type="button"
      title={liked ? 'Unlike' : 'Like'}
      aria-label={liked ? 'Unlike' : 'Like'}
      aria-pressed={liked}
      onClick={(e) => {
        e.stopPropagation();
        mutation.mutate(!liked);
      }}
      className={`flex items-center justify-center rounded-full transition-colors [@media(hover:none)]:p-1.5 ${
        liked ? 'bg-black/40 text-rose-500' : 'bg-black/40 text-white/85 hover:text-rose-400'
      } hover:cursor-pointer`}
    >
      <Heart size={dimSize} fill={liked ? 'currentColor' : 'none'} />
    </button>
  );
}
