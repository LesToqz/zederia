-- The website's own counts: visitors, page views and clicks on the installer's download button.
-- website/assets/js/site.js calls public.track(); the numbers are read in the Supabase dashboard,
-- from stats.totals and stats.by_day. The schema stats is not one the web API serves.
--
-- No cookies and no addresses: a visitor is a hash of address, browser and a random salt that lasts
-- one day (UTC). Yesterday's salt is deleted, so a hash can't be tried against an address afterwards,
-- and somebody who comes back on another day counts again.

create schema if not exists stats;
revoke all on schema stats from public;

create table stats.salt (
  day date primary key,
  salt text not null
);

create table stats.visitors (
  day date not null,
  visitor bytea not null,
  page_views integer not null default 0,
  download_clicks integer not null default 0,
  primary key (day, visitor)
);

alter table stats.salt enable row level security;
alter table stats.visitors enable row level security;

create function public.track(event text) returns void
language plpgsql security definer set search_path = '' as $$
declare
  today constant date := (now() at time zone 'utc')::date;
  headers constant json := nullif(current_setting('request.headers', true), '')::json;
  address constant text := coalesce(headers ->> 'cf-connecting-ip',
                                    trim(split_part(headers ->> 'x-forwarded-for', ',', 1)));
begin
  if event is null or event not in ('visit', 'download') then
    raise exception 'unknown event' using errcode = '22023';
  end if;
  if coalesce(address, '') = '' then
    return;
  end if;

  insert into stats.salt values (today, gen_random_uuid()::text) on conflict do nothing;
  delete from stats.salt where day < today;

  -- Anybody can call this. The limit keeps a script from filling the free plan's 500 MB.
  insert into stats.visitors as v (day, visitor, page_views, download_clicks)
  select today,
         sha256(convert_to(concat_ws('|', s.salt, address, headers ->> 'user-agent'), 'UTF8')),
         (event = 'visit')::integer,
         (event = 'download')::integer
  from stats.salt s
  where s.day = today
    and (select count(*) from stats.visitors t where t.day = today) < 20000
  on conflict (day, visitor) do update
    set page_views = v.page_views + excluded.page_views,
        download_clicks = v.download_clicks + excluded.download_clicks;
end;
$$;

revoke all on function public.track(text) from public;
grant execute on function public.track(text) to anon;

create view stats.by_day as
select day,
       count(*) as visitors,
       sum(page_views) as page_views,
       count(*) filter (where download_clicks > 0) as visitors_who_downloaded,
       sum(download_clicks) as download_clicks
from stats.visitors
group by day
order by day desc;

create view stats.totals as
select count(*) as visitors,
       coalesce(sum(page_views), 0) as page_views,
       count(*) filter (where download_clicks > 0) as visitors_who_downloaded,
       coalesce(sum(download_clicks), 0) as download_clicks,
       min(day) as counting_since
from stats.visitors;
